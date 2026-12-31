// Only the child process. Both user and kernel time, across all its threads.
use std::{io, process::Child};

#[cfg(target_os = "linux")]
pub fn seconds(child: &Child) -> io::Result<f64> {
    unsafe {
        let mut clock = 0;
        let err = libc::clock_getcpuclockid(child.id() as _, &mut clock);
        if err != 0 {
            return Err(io::Error::from_raw_os_error(err));
        }
        let mut stamp = std::mem::zeroed();
        if libc::clock_gettime(clock, &mut stamp) != 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(stamp.tv_sec as f64 + stamp.tv_nsec as f64 * 1e-9)
    }
}

#[cfg(windows)]
pub fn seconds(child: &Child) -> io::Result<f64> {
    use std::os::windows::io::{AsRawHandle, RawHandle};
    #[link(name = "kernel32")]
    extern "system" {
        fn GetProcessTimes(
            handle: RawHandle,
            creation: *mut u64,
            exit: *mut u64,
            kernel: *mut u64,
            user: *mut u64,
        ) -> i32;
    }
    let (mut creation, mut exit, mut kernel, mut user) = (0, 0, 0, 0);
    // FILETIME contains two consecutive DWORDs in little-endian order.
    let ok = unsafe {
        GetProcessTimes(
            child.as_raw_handle(),
            &mut creation,
            &mut exit,
            &mut kernel,
            &mut user,
        )
    };
    if ok == 0 {
        return Err(io::Error::last_os_error());
    }
    Ok((kernel + user) as f64 * 1e-7)
}

#[cfg(target_os = "macos")]
pub fn seconds(child: &Child) -> io::Result<f64> {
    unsafe {
        let mut task: libc::proc_taskinfo = std::mem::zeroed();
        let size = std::mem::size_of_val(&task) as i32;
        let n = libc::proc_pidinfo(
            child.id() as _,
            libc::PROC_PIDTASKINFO,
            0,
            (&mut task as *mut libc::proc_taskinfo).cast(),
            size,
        );
        if n != size {
            return Err(io::Error::last_os_error());
        }
        Ok((task.pti_total_user + task.pti_total_system) as f64 * 1e-9)
    }
}
