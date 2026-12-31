//! Local-only HTTP comparison. Each client maintains one HTTP/1.1 connection
//! with one outstanding request. The server and load driver share a runtime.
mod cpu;

use bytes::Bytes;
use clap::Parser;
use http_body_util::{BodyExt, Full};
use hyper::{body::Incoming, client::conn::http1, service::service_fn, Request, Response};
use hyper_util::rt::TokioIo;
use serde_json::{json, Value};
use std::{
    convert::Infallible,
    fs,
    path::PathBuf,
    process::{Child, Command, Stdio},
    sync::LazyLock,
    time::{Duration, Instant},
};
use tokio::{
    net::{TcpListener, TcpStream},
    task::JoinSet,
    time::{sleep, timeout},
};

type Error = Box<dyn std::error::Error + Send + Sync>;
type Result<T> = std::result::Result<T, Error>;
type Sender = http1::SendRequest<Full<Bytes>>;

#[derive(Parser)]
#[command(about)]
struct Options {
    #[arg(long)]
    candidate: PathBuf,
    #[arg(long)]
    baseline: Option<PathBuf>,
    #[arg(long, value_delimiter = ',', default_value = "16,32,64,128")]
    concurrency: Vec<usize>,
    #[arg(long, default_value_t = 1.0)]
    warmup: f64,
    #[arg(long, default_value_t = 5.0)]
    seconds: f64,
    #[arg(long, default_value="both", value_parser=["scoped","alias","both"])]
    path: String,
    #[arg(long, default_value="both", value_parser=["off","on","both"])]
    stats: String,
    /// Pass --threads to the Pulse processes. Omit to test their defaults.
    #[arg(long)]
    threads: Option<usize>,
    #[arg(long, default_value_t = 1)]
    repeat: usize,
    /// Omit the direct connection throughput control at concurrency 32.
    #[arg(long)]
    skip_direct: bool,
    #[arg(long, default_value = "bench.json")]
    output: PathBuf,
}

const SCOPED: &str = "/p/alpha/v1/bench";
const ALIAS: &str = "/v1/chat/completions";
const DIRECT: &str = "/v1/bench";
const REPLY: &[u8] = br#"{"choices":[],"usage":{"prompt_tokens":10,"completion_tokens":2}}"#;
static BODY: LazyLock<Bytes> = LazyLock::new(|| {
    let prefix = r#"{"model":"fast","messages":[{"role":"user","content":"fast "#;
    let suffix = r#""}]}"#;
    format!(
        "{}{}{}",
        prefix,
        "x".repeat(32768 - prefix.len() - suffix.len()),
        suffix
    )
    .into()
});
static REWRITTEN: LazyLock<Bytes> = LazyLock::new(|| {
    std::str::from_utf8(&BODY)
        .unwrap()
        .replacen("fast", "pro", 1)
        .into()
});

async fn mock(req: Request<Incoming>) -> std::result::Result<Response<Full<Bytes>>, Infallible> {
    let session = req
        .headers()
        .get("x-session-id")
        .map(|v| v.as_bytes())
        .unwrap_or_default();
    let valid = req.method() == "POST"
        && req.headers().get("authorization").is_some_and(|v| v == "Bearer bench-upstream")
        // Pulse preserves the explicit ID. rustgw may mint one instead.
        && (session == b"bench-session" || session.starts_with(b"ses_"));
    let expected = match req.uri().path() {
        DIRECT => &*BODY,
        ALIAS => &*REWRITTEN,
        _ => return Ok(reply(false)),
    };
    // Compare frames as they arrive rather than concatenating 32 KiB per request.
    let mut rest = expected.as_ref();
    let mut body = req.into_body();
    while let Some(frame) = body.frame().await {
        let Ok(frame) = frame else {
            return Ok(reply(false));
        };
        if let Some(data) = frame.data_ref() {
            let Some(next) = rest.strip_prefix(data.as_ref()) else {
                return Ok(reply(false));
            };
            rest = next;
        }
    }
    Ok(reply(valid && rest.is_empty()))
}

fn reply(valid: bool) -> Response<Full<Bytes>> {
    Response::builder()
        .status(if valid { 200 } else { 422 })
        .header("content-type", "application/json")
        .body(Full::new(Bytes::from_static(if valid {
            REPLY
        } else {
            b"invalid upstream request"
        })))
        .unwrap()
}

async fn start_mock() -> Result<u16> {
    let listener = TcpListener::bind(("127.0.0.1", 0)).await?;
    let port = listener.local_addr()?.port();
    tokio::spawn(async move {
        while let Ok((socket, _)) = listener.accept().await {
            tokio::spawn(async move {
                let _ = socket.set_nodelay(true);
                let _ = hyper::server::conn::http1::Builder::new()
                    .serve_connection(TokioIo::new(socket), service_fn(mock))
                    .await;
            });
        }
    });
    Ok(port)
}

async fn connect(port: u16) -> Result<Sender> {
    let socket = TcpStream::connect(("127.0.0.1", port)).await?;
    socket.set_nodelay(true)?;
    let (sender, connection) = http1::handshake(TokioIo::new(socket)).await?;
    tokio::spawn(connection);
    Ok(sender)
}

struct Gateway {
    child: Child,
    config: PathBuf,
    port: u16,
}

impl Drop for Gateway {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
        let _ = fs::remove_file(&self.config);
    }
}

async fn launch(
    path: &PathBuf,
    upstream: u16,
    stats: bool,
    threads: Option<usize>,
) -> Result<Gateway> {
    let listener = TcpListener::bind(("127.0.0.1", 0)).await?;
    let port = listener.local_addr()?.port();
    let config =
        std::env::temp_dir().join(format!("pulse-bench-{}-{port}.json", std::process::id()));
    let settings = json!({
        "listen":"127.0.0.1", "port":port, "reload_secs":0, "stats":{"enabled":stats},
        "default_provider":"alpha",
        "providers":[{"name":"alpha","base_url":format!("http://127.0.0.1:{upstream}"),
            "api_key":"bench-upstream","session_header":"x-session-id","proxy_no_proxy":"127.0.0.1"}],
        "model_aliases":{"fast":{"provider":"alpha","model":"pro"}},
        "client_keys":[{"label":"bench","key":"bench-client","allow":["127.0.0.1/32"]}]
    });
    let file = fs::File::create_new(&config)?;
    serde_json::to_writer(file, &settings)?;
    let mut cmd = Command::new(path);
    cmd.arg("--config")
        .arg(&config)
        .stdout(Stdio::null())
        .env("PULSE_ADMIN_TOKEN", "bench-only");
    if let Some(n) = threads {
        cmd.arg("--threads").arg(n.to_string());
    }
    drop(listener);
    let child = cmd.spawn().inspect_err(|_| {
        let _ = fs::remove_file(&config);
    })?;
    let mut gateway = Gateway {
        child,
        config,
        port,
    };
    for _ in 0..200 {
        if let Some(status) = gateway.child.try_wait()? {
            return Err(format!("{} exited at startup ({status})", path.display()).into());
        }
        if let Ok(mut client) = connect(port).await {
            let probe = Request::get("/v1/models")
                .header("host", "127.0.0.1")
                .body(Full::new(Bytes::new()))?;
            let response = timeout(Duration::from_secs(5), client.send_request(probe)).await??;
            if response.status() != 401 {
                return Err(format!("auth check failed: {}", response.status()).into());
            }
            return Ok(gateway);
        }
        sleep(Duration::from_millis(25)).await;
    }
    Err("gateway startup timeout".into())
}

#[derive(Default)]
struct Sample {
    ns: Vec<u64>,
    max_ns: u64,
    errors: usize,
    reconnects: usize,
    drained: usize,
}

async fn request(
    sender: &mut Option<Sender>,
    port: u16,
    request: Request<Full<Bytes>>,
) -> Result<()> {
    if sender.is_none() {
        *sender = Some(connect(port).await?);
    }
    let response = sender.as_mut().unwrap().send_request(request).await?;
    let status = response.status();
    let body = response.into_body().collect().await?.to_bytes();
    if status != 200 || body.as_ref() != REPLY {
        return Err(format!("HTTP {status} or response body mismatch").into());
    }
    Ok(())
}

async fn worker(port: u16, path: &'static str, start: Instant, stop: Instant) -> Sample {
    let req = Request::post(path)
        .header("host", format!("127.0.0.1:{port}"))
        .header("content-type", "application/json")
        .header(
            "authorization",
            if path == DIRECT {
                "Bearer bench-upstream"
            } else {
                "Bearer bench-client"
            },
        )
        .header("x-session-id", "bench-session")
        .body(Full::new(BODY.clone()))
        .unwrap();
    let mut sender: Option<Sender> = None;
    let mut sample = Sample::default();
    loop {
        let then = Instant::now();
        if then >= stop {
            break;
        }
        if sender.as_ref().is_some_and(|s| s.is_closed()) {
            sample.reconnects += 1;
            sender = None;
        }
        let reply = timeout(
            Duration::from_secs(30),
            request(&mut sender, port, req.clone()),
        )
        .await;
        let now = Instant::now();
        let ns = (now - then).as_nanos() as u64;
        if !matches!(reply, Ok(Ok(()))) {
            if sample.errors == 0 {
                eprintln!("Invalid request on {path}: {reply:?}")
            }
            sample.errors += 1;
            sender = None;
        } else if now >= start {
            sample.max_ns = sample.max_ns.max(ns);
            if now <= stop {
                sample.ns.push(ns)
            } else {
                sample.drained += 1
            }
        }
    }
    sample
}

async fn measure(
    opts: &Options,
    gw: Option<&Gateway>,
    mock: u16,
    path: &'static str,
    n: usize,
) -> Result<Value> {
    let port = gw.map_or(mock, |g| g.port);
    let mut jobs = JoinSet::new();
    let start = Instant::now() + Duration::from_secs_f64(opts.warmup);
    let stop = start + Duration::from_secs_f64(opts.seconds);
    for _ in 0..n {
        jobs.spawn(worker(port, path, start, stop));
    }
    // The coordinator runs on the main thread; Tokio workers continue independently.
    let cpu = || gw.map_or(Ok(0.), |g| cpu::seconds(&g.child));
    std::thread::sleep(start.saturating_duration_since(Instant::now()));
    let t0 = Instant::now();
    let before = cpu()?;
    std::thread::sleep(stop.saturating_duration_since(Instant::now()));
    let after = cpu()?;
    let cpu_interval = t0.elapsed().as_secs_f64();
    let mut latencies = Vec::new();
    let (mut errors, mut reconnects, mut max_ns, mut drained, mut active) = (0, 0, 0, 0, 0);
    while let Some(job) = jobs.join_next().await {
        let sample = job?;
        active += usize::from(!sample.ns.is_empty());
        latencies.extend(sample.ns);
        errors += sample.errors;
        reconnects += sample.reconnects;
        max_ns = max_ns.max(sample.max_ns);
        drained += sample.drained;
    }
    let elapsed = start.elapsed().as_secs_f64();
    latencies.sort_unstable();
    let count = latencies.len();
    let percentile = |p: usize| {
        latencies
            .get((count * p).div_ceil(100).saturating_sub(1))
            .map(|&v| v as f64 / 1e6)
    };
    let rps = count as f64 / opts.seconds;
    let cores = (after - before) / cpu_interval;
    Ok(json!({
        "concurrency":n, "clients_with_completions":active, "success":count, "errors":errors,
        "reconnects":reconnects,"drained":drained, "rps":rps,
        "wall_seconds": elapsed, "effective_rps":count as f64 / elapsed, "p50_ms":percentile(50),
        "p99_ms":percentile(99), "max_ms":max_ns as f64/1e6,
        "cpu_cores":gw.map(|_|cores), "cpu_ms_per_request":gw.filter(|_|count>0).map(|_|1000.*cores/rps),
        "cpu_sample_seconds":cpu_interval
    }))
}

#[tokio::main]
async fn main() -> Result<()> {
    let options = Options::parse();
    if !(0.0..=60.).contains(&options.warmup)
        || !(0.01..=60.).contains(&options.seconds)
        || options.concurrency.iter().any(|n| !(1..=512).contains(n))
        || options.repeat == 0
    {
        return Err("invalid window or concurrency".into());
    }
    let mock = start_mock().await?;
    let mut cases = vec![];
    let mut failed = false;
    let mut save = |mut row: Value,
                    label: &str,
                    route: &str,
                    stats: bool,
                    round: usize|
     -> Result<()> {
        row["label"] = label.into();
        row["path"] = route.into();
        row["stats"] = stats.into();
        row["round"] = round.into();
        println!("{:<10} {:6} {:5} {:3}/{:<3} clients {:8.0} rps p50 {:7.3} p99 {:7.3} max {:8.3} ms CPU {:6.4} ms/req {:5.2} cores err {}",
            label,route,stats,row["clients_with_completions"],row["concurrency"],row["rps"].as_f64().unwrap_or_default(),
            row["p50_ms"].as_f64().unwrap_or_default(),row["p99_ms"].as_f64().unwrap_or_default(),
            row["max_ms"].as_f64().unwrap_or_default(),row["cpu_ms_per_request"].as_f64().unwrap_or_default(),
            row["cpu_cores"].as_f64().unwrap_or_default(),row["errors"]);
        failed |= row["errors"] != 0 || row["success"] == 0
            || row["clients_with_completions"] != row["concurrency"] || row["reconnects"] != 0;
        cases.push(row);
        let report = json!({"os":std::env::consts::OS, "arch":std::env::consts::ARCH,
            "workers":std::thread::available_parallelism()?.get(), "warmup":options.warmup,
            "seconds":options.seconds,"body_bytes":BODY.len(),"threads":options.threads,"results":cases});
        fs::write(&options.output, serde_json::to_vec_pretty(&report)?)?;
        Ok(())
    };
    if !options.skip_direct {
        save(
            measure(&options, None, mock, DIRECT, 32).await?,
            "direct",
            "direct",
            false,
            0,
        )?;
    }
    let mut programs = Vec::new();
    if let Some(path) = &options.baseline {
        programs.push(("baseline", path));
    }
    programs.push(("candidate", &options.candidate));
    for round in 1..=options.repeat {
        for (flag, stats) in [("off", false), ("on", true)] {
            if options.stats != "both" && options.stats != flag {
                continue;
            }
            for (route, path) in [("scoped", SCOPED), ("alias", ALIAS)] {
                if options.path != "both" && options.path != route {
                    continue;
                }
                for &n in &options.concurrency {
                    for &(label, bin) in &programs {
                        let gateway = launch(bin, mock, stats, options.threads).await?;
                        let row = measure(&options, Some(&gateway), mock, path, n).await?;
                        save(row, label, route, stats, round)?;
                    }
                }
            }
        }
        programs.reverse();
    }
    if failed {
        return Err("invalid sample; inspect errors and successful requests".into());
    }
    Ok(())
}
