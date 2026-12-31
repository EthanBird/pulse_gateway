//! Loopback Responses benchmark. One outstanding turn per socket. The mock
//! verifies upstream data before issuing a response the client can count.
#[path = "../../src/cpu.rs"]
mod cpu;

use clap::Parser;
use futures_util::{SinkExt, StreamExt};
use serde_json::{json, Value};
use std::{
    fmt::Write,
    fs,
    path::{Path, PathBuf},
    process::{Child, Command, Stdio},
    sync::{
        atomic::{AtomicUsize, Ordering::Relaxed},
        Arc,
    },
    time::{Duration, Instant},
};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::{TcpListener, TcpStream},
    task::JoinSet,
    time::{sleep, timeout},
};
use tokio_tungstenite::{
    accept_hdr_async, client_async,
    tungstenite::{
        client::IntoClientRequest,
        error::ProtocolError,
        handshake::server::{Request, Response},
        Error as WsError, Message,
    },
};

type Result<T> = std::result::Result<T, Box<dyn std::error::Error + Send + Sync>>;
const HOST: &str = "127.0.0.1";
const PATH: &str = "/v1/responses";
const WAIT: Duration = Duration::from_secs(3);

#[derive(Parser)]
#[command(about)]
struct Options {
    #[arg(long)]
    baseline: Option<PathBuf>,
    #[arg(long)]
    candidate: PathBuf,
    #[arg(long, value_delimiter = ',', default_value = "8,32,128")]
    concurrency: Vec<usize>,
    #[arg(long, default_value_t = 1.)]
    warmup: f64,
    #[arg(long, default_value_t = 3.)]
    seconds: f64,
    #[arg(long, default_value_t = 32)]
    chain: usize,
    #[arg(long, default_value_t = 1024)]
    size: usize,
    #[arg(long)]
    stats: bool,
    #[arg(long)]
    threads: Option<usize>,
    #[arg(long, default_value = "ws_results.json")]
    output: PathBuf,
}

#[derive(Default)]
struct Mock {
    connections: AtomicUsize,
    full: AtomicUsize,
    delta: AtomicUsize,
    errors: AtomicUsize,
}

async fn listener() -> Result<TcpListener> {
    loop {
        let socket = TcpListener::bind((HOST, 0)).await?;
        if socket.local_addr()?.port() != 8126 {
            return Ok(socket);
        }
    }
}

fn answer(sid: &str, turn: usize) -> String {
    format!(
        r#"{{"type":"response.completed","response":{{"id":"resp_{sid}_{turn}","status":"completed","output":[]}}}}"#
    )
}

async fn upstream(socket: TcpStream, counts: &Mock, chain: usize, size: usize) -> Result<()> {
    socket.set_nodelay(true)?;
    let mut header = String::new();
    let mut ws = accept_hdr_async(socket, |req: &Request, resp: Response| {
        if req
            .uri()
            .path_and_query()
            .is_some_and(|v| v.as_str() == PATH)
            && req
                .headers()
                .get("authorization")
                .is_some_and(|h| h == "Bearer bench-upstream")
        {
            if let Some(value) = req
                .headers()
                .get("x-session-id")
                .and_then(|v| v.to_str().ok())
            {
                header = value.to_owned();
            }
        }
        Ok(resp)
    })
    .await?;
    if header.is_empty() {
        return Err("upstream path, credentials or session header mismatch".into());
    }
    counts.connections.fetch_add(1, Relaxed);
    let mut sid = String::new();
    let mut turn = 0;
    while let Some(frame) = ws.next().await {
        // Some proxies drop the upstream socket on a downstream close. Only
        // accept idle teardown. Frame accounting still catches missing turns.
        let frame = match frame {
            Err(WsError::Protocol(ProtocolError::ResetWithoutClosingHandshake)) if turn > 0 => {
                break
            }
            Err(WsError::Io(e))
                if turn > 0
                    && matches!(
                        e.kind(),
                        std::io::ErrorKind::ConnectionReset | std::io::ErrorKind::ConnectionAborted
                    ) =>
            {
                break
            }
            other => other?,
        };
        let message = match frame {
            Message::Text(data) => data,
            Message::Close(_) => break,
            Message::Ping(_) | Message::Pong(_) => continue,
            _ => return Err("expected text frame".into()),
        };
        let v: Value = serde_json::from_str(message.as_str())?;
        let user = &v["input"][0];
        let content = &user["content"][0];
        if v["type"] != "response.create"
            || v["model"] != "bench-model"
            || v["input"].as_array().map(Vec::len) != Some(1)
            || user["role"] != "user"
            || user["type"] != "message"
            || user["content"].as_array().map(Vec::len) != Some(1)
            || content["type"] != "input_text"
        {
            return Err("expected one new user message".into());
        }
        let text = content["text"].as_str().ok_or("no message text")?;
        if turn == 0 {
            sid = text
                .split_once(':')
                .ok_or("missing session marker")?
                .0
                .to_owned();
            // Pulse preserves the explicit ID. rustgw can mint a ses_ ID.
            if header != sid && !header.starts_with("ses_") {
                return Err("wrong upstream session".into());
            }
        }
        let prefix = format!("{sid}:{turn:09}");
        if text.len() != size
            || !text
                .strip_prefix(&prefix)
                .is_some_and(|tail| tail.bytes().all(|b| b == b'x'))
        {
            return Err("wrong message bytes or turn number".into());
        }
        if turn % chain == 0 {
            if v.get("previous_response_id").is_some() {
                return Err("history wasn't reset".into());
            }
            counts.full.fetch_add(1, Relaxed);
        } else {
            if v["previous_response_id"] != format!("resp_{sid}_{}", turn - 1) {
                return Err("wrong previous_response_id".into());
            }
            counts.delta.fetch_add(1, Relaxed);
        }
        ws.send(Message::text(answer(&sid, turn))).await?;
        turn += 1;
    }
    Ok(())
}

async fn start_mock(opts: &Options) -> Result<(u16, Arc<Mock>, tokio::task::JoinHandle<()>)> {
    let sock = listener().await?;
    let port = sock.local_addr()?.port();
    let (size, chain) = (opts.size, opts.chain);
    let counts = Arc::new(Mock::default());
    let shared = counts.clone();
    let server = tokio::spawn(async move {
        while let Ok((socket, _)) = sock.accept().await {
            let counters = shared.clone();
            tokio::spawn(async move {
                if let Err(err) = upstream(socket, &counters, chain, size).await {
                    if counters.errors.fetch_add(1, Relaxed) == 0 {
                        eprintln!("Upstream validation: {err}");
                    }
                }
            });
        }
    });
    Ok((port, counts, server))
}

struct Gateway {
    child: Child,
    folder: PathBuf,
    port: u16,
}
impl Drop for Gateway {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
        let _ = fs::remove_dir_all(&self.folder);
    }
}

async fn launch(path: &Path, upstream: u16, opts: &Options) -> Result<Gateway> {
    let reservation = listener().await?;
    let port = reservation.local_addr()?.port();
    let settings = json!({
        "listen":HOST,"port":port,"reload_secs":0,"stats":{"enabled":opts.stats},
        "default_provider":"mock","client_api_key":"bench-client","ws_incremental_models":["bench-model"],
        "providers":[{"name":"mock","base_url":format!("http://{HOST}:{upstream}"),
            "ws_base_url":format!("ws://{HOST}:{upstream}"),"ws_path":PATH,"proxy_no_proxy":HOST,
            "api_key":"bench-upstream","session_header":"x-session-id"}]
    });
    let mut cmd = Command::new(path.canonicalize()?);
    for (key, _) in std::env::vars_os() {
        let upper = key.to_string_lossy().to_ascii_uppercase();
        if upper.starts_with("PULSE_") || upper.ends_with("_PROXY") {
            cmd.env_remove(key);
        }
    }
    let folder = std::env::temp_dir().join(format!("pulse-ws-{}-{port}", std::process::id()));
    fs::create_dir(&folder)?;
    fs::write(folder.join("bench.json"), serde_json::to_vec(&settings)?)?;
    cmd.current_dir(&folder)
        .args(["--config", "bench.json"])
        .env("PULSE_ADMIN_TOKEN", "bench-only")
        .env("NO_PROXY", HOST)
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    if let Some(n) = opts.threads {
        cmd.arg("--threads").arg(n.to_string());
    }
    drop(reservation);
    let child = cmd.spawn().inspect_err(|_| {
        let _ = fs::remove_dir_all(&folder);
    })?;
    let mut gw = Gateway {
        child,
        folder,
        port,
    };
    let deadline = Instant::now() + Duration::from_secs(10);
    while Instant::now() < deadline {
        if let Some(status) = gw.child.try_wait()? {
            return Err(format!("gateway exited at startup: {status}").into());
        }
        if let Ok(mut probe) = TcpStream::connect((HOST, port)).await {
            probe
                .write_all(
                    b"GET /v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n",
                )
                .await?;
            let mut reply = [0; 12];
            timeout(WAIT, probe.read_exact(&mut reply)).await??;
            if !reply.ends_with(b" 401") {
                return Err("unauthenticated access wasn't rejected".into());
            }
            return Ok(gw);
        }
        sleep(Duration::from_millis(25)).await;
    }
    Err("gateway startup timeout".into())
}

#[derive(Clone, Copy)]
struct Window {
    port: u16,
    chain: usize,
    size: usize,
    start: Instant,
    stop: Instant,
}
#[derive(Default)]
struct Session {
    times: Vec<u64>,
    errors: usize,
    reconnects: usize,
    warmup: usize,
    drained: usize,
    delta: usize,
    delta_all: usize,
    max_ns: u64,
}

async fn conversation(w: Window, sid: &str, sample: &mut Session) -> Result<()> {
    let mut socket = timeout(WAIT, async {
        let tcp = TcpStream::connect((HOST, w.port)).await?;
        tcp.set_nodelay(true)?;
        let mut req = format!("ws://{HOST}:{}/p/mock{PATH}", w.port).into_client_request()?;
        req.headers_mut()
            .insert("authorization", "Bearer bench-client".parse()?);
        req.headers_mut().insert("x-session-id", sid.parse()?);
        let (ws, _) = client_async(req, tcp).await?;
        Result::Ok(ws)
    })
    .await??;
    let mut history = String::from(r#"{"type":"response.create","model":"bench-model","input":["#);
    let head = history.len();
    let padding = "x".repeat(w.size - sid.len() - 10);
    for turn in 0.. {
        let delta = turn % w.chain != 0;
        if delta {
            history.push(',');
        } else {
            history.truncate(head);
        }
        write!(
            history,
            r#"{{"type":"message","role":"user","content":[{{"type":"input_text","text":"{sid}:{turn:09}{padding}"}}]}}"#
        )?;
        let mut wire = history.clone();
        wire.push_str("]}");
        let expected = answer(sid, turn);
        let begin = Instant::now();
        if begin >= w.stop {
            break;
        }
        let reply = timeout(WAIT, async {
            socket.send(Message::text(wire)).await?;
            Result::Ok(
                socket
                    .next()
                    .await
                    .ok_or("gateway closed the connection")??,
            )
        })
        .await??;
        let now = Instant::now();
        if !matches!(reply, Message::Text(data) if data.as_str()==expected) {
            return Err("missing or incorrect response.completed frame".into());
        }
        sample.delta_all += usize::from(delta);
        if now < w.start {
            sample.warmup += 1;
            continue;
        }
        let ns = (now - begin).as_nanos() as u64;
        sample.max_ns = sample.max_ns.max(ns);
        if now >= w.stop {
            sample.drained += 1;
            break;
        }
        sample.times.push(ns);
        sample.delta += usize::from(delta);
    }
    let _ = timeout(WAIT, socket.close(None)).await;
    Ok(())
}

#[cfg(target_os = "linux")]
fn rss(child: &Child) -> Result<u64> {
    let line = fs::read_to_string(format!("/proc/{}/statm", child.id()))?;
    let pages = line
        .split_ascii_whitespace()
        .nth(1)
        .ok_or("missing resident pages")?
        .parse::<u64>()?;
    Ok(pages * unsafe { libc::sysconf(libc::_SC_PAGESIZE) } as u64)
}

#[cfg(windows)]
fn rss(child: &Child) -> Result<u64> {
    use std::os::windows::io::{AsRawHandle, RawHandle};
    #[repr(C)]
    #[derive(Default)]
    struct Memory {
        size: u32,
        faults: u32,
        peak: usize,
        working_set: usize,
        other: [usize; 6],
    }
    #[link(name = "psapi")]
    extern "system" {
        fn GetProcessMemoryInfo(handle: RawHandle, memory: *mut Memory, bytes: u32) -> i32;
    }
    let mut info = Memory::default();
    let n = std::mem::size_of_val(&info) as u32;
    if unsafe { GetProcessMemoryInfo(child.as_raw_handle(), &mut info, n) } == 0 {
        return Err(std::io::Error::last_os_error().into());
    }
    Ok(info.working_set as u64)
}

#[cfg(target_os = "macos")]
fn rss(child: &Child) -> Result<u64> {
    unsafe {
        let mut task: libc::proc_taskinfo = std::mem::zeroed();
        let size = std::mem::size_of_val(&task) as i32;
        if libc::proc_pidinfo(
            child.id() as _,
            libc::PROC_PIDTASKINFO,
            0,
            (&mut task as *mut libc::proc_taskinfo).cast(),
            size,
        ) != size
        {
            return Err(std::io::Error::last_os_error().into());
        }
        Ok(task.pti_resident_size)
    }
}

async fn measure(opts: &Options, gw: &Gateway, mock: &Mock, n: usize) -> Result<Value> {
    let start = Instant::now() + Duration::from_secs_f64(opts.warmup);
    let stop = start + Duration::from_secs_f64(opts.seconds);
    let window = Window {
        start,
        stop,
        port: gw.port,
        chain: opts.chain,
        size: opts.size,
    };
    let mut tasks = JoinSet::new();
    for i in 0..n {
        tasks.spawn(async move {
            let mut sample = Session::default();
            let mut first = None;
            while Instant::now() < stop {
                sample.reconnects = sample.errors;
                let sid = format!("{i}-{}", sample.reconnects);
                match conversation(window, &sid, &mut sample).await {
                    Ok(()) => break,
                    Err(e) => {
                        if first.is_none() {
                            first = Some(e.to_string());
                        }
                        sample.errors += 1;
                        sleep(Duration::from_millis(25)).await;
                    }
                }
            }
            (i, sample, first)
        });
    }
    // Only the main thread sleeps. Driver and mock tasks have no pacing.
    std::thread::sleep(start.saturating_duration_since(Instant::now()));
    let t0 = Instant::now();
    let before = cpu::seconds(&gw.child)?;
    let rss_start = rss(&gw.child)?;
    std::thread::sleep(stop.saturating_duration_since(Instant::now()));
    let after = cpu::seconds(&gw.child)?;
    let interval = t0.elapsed().as_secs_f64();
    let rss_end = rss(&gw.child)?;
    let mut totals = Session::default();
    let mut sessions = vec![Value::Null; n];
    let mut active = 0;
    while let Some(result) = tasks.join_next().await {
        let (index, s, first) = result?;
        sessions[index] = json!({"session":index,"success":s.times.len(),"delta":s.delta,
            "warmup":s.warmup,"drained":s.drained,"errors":s.errors,"reconnects":s.reconnects,
            "first_error":first});
        active += usize::from(!s.times.is_empty());
        totals.times.extend(s.times);
        totals.warmup += s.warmup;
        totals.drained += s.drained;
        totals.errors += s.errors;
        totals.reconnects += s.reconnects;
        totals.delta += s.delta;
        totals.delta_all += s.delta_all;
        totals.max_ns = totals.max_ns.max(s.max_ns);
    }
    totals.times.sort_unstable();
    let success = totals.times.len();
    let ms = |p: usize| {
        totals
            .times
            .get((success * p).div_ceil(100).saturating_sub(1))
            .map(|&v| v as f64 / 1e6)
    };
    let rps = success as f64 / opts.seconds;
    let cores = (after - before) / interval;
    let (full, delta, connections, errors) = (
        mock.full.load(Relaxed),
        mock.delta.load(Relaxed),
        mock.connections.load(Relaxed),
        mock.errors.load(Relaxed),
    );
    let valid = totals.errors == 0
        && totals.reconnects == 0
        && active == n
        && connections == n
        && errors == 0
        && totals.delta > 0
        && delta == totals.delta_all
        && full + delta == totals.warmup + success + totals.drained;
    Ok(json!({
        "valid":valid,"concurrency":n,"sessions_with_completions":active,
        "success":success,"delta":totals.delta,"delta_all":totals.delta_all,
        "errors":totals.errors,"reconnects":totals.reconnects,"warmup":totals.warmup,
        "drained":totals.drained,"rps":rps,"p50_ms":ms(50),"p99_ms":ms(99),
        "max_ms":totals.max_ns as f64/1e6,"cpu_cores":cores,"cpu_sample_seconds":interval,
        "cpu_ms_per_turn":(success>0).then(||1000.*cores/rps),
        "rss_start_bytes":rss_start,"rss_bytes":rss_end,
        "mock":{"full":full,"delta":delta,"connections":connections,"errors":errors},
        "sessions":sessions
    }))
}

async fn point(opts: &Options, path: &Path, n: usize) -> Result<Value> {
    let (port, mock, server) = start_mock(opts).await?;
    let result = match launch(path, port, opts).await {
        Ok(gw) => measure(opts, &gw, &mock, n).await,
        Err(error) => Err(error),
    };
    server.abort();
    result
}

#[tokio::main]
async fn main() -> Result<()> {
    let opts = Options::parse();
    if !(0.0..=60.).contains(&opts.warmup)
        || !(0.05..=60.).contains(&opts.seconds)
        || opts.concurrency.iter().any(|n| !(1..=512).contains(n))
        || opts.size < 32
        || opts.chain < 2
        || opts.chain.saturating_mul(opts.size.saturating_add(100)) > 8 * 1024 * 1024
    {
        return Err("invalid concurrency, duration, chain length or message size".into());
    }
    let mut programs = vec![];
    if let Some(old) = &opts.baseline {
        programs.push(("baseline", old));
    }
    programs.push(("candidate", &opts.candidate));
    let mut rows = Vec::new();
    let mut failed = false;
    for &n in &opts.concurrency {
        for &(label, path) in &programs {
            let mut row = point(&opts, path, n).await.unwrap_or_else(|e| {
                eprintln!("{label} {n}: {e}");
                json!({"concurrency":n,"valid":false,"errors":1,"failure":e.to_string()})
            });
            row["label"] = label.into();
            println!("{label:9} {:3}/{n:<3} sessions {:8.0} turns/s p50 {:6.3} p99 {:6.3} ms CPU {:6.4} ms/turn {:.2} cores, err {} reconnect {} valid {}",
                     row["sessions_with_completions"],row["rps"].as_f64().unwrap_or_default(),
                     row["p50_ms"].as_f64().unwrap_or_default(),row["p99_ms"].as_f64().unwrap_or_default(),
                     row["cpu_ms_per_turn"].as_f64().unwrap_or_default(),row["cpu_cores"].as_f64().unwrap_or_default(),
                     row["errors"],row["reconnects"],row["valid"]);
            failed |= row["valid"] != true;
            rows.push(row);
            let report = json!({"os":std::env::consts::OS,"arch":std::env::consts::ARCH,
                "workers":std::thread::available_parallelism()?.get(),"warmup":opts.warmup,
                "seconds":opts.seconds,"size":opts.size,"chain":opts.chain,"stats":opts.stats,
                "threads":opts.threads,"results":rows});
            fs::write(&opts.output, serde_json::to_vec_pretty(&report)?)?;
        }
    }
    if failed {
        return Err("invalid WS benchmark; inspect session and mock counters".into());
    }
    Ok(())
}
