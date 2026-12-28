//! From here on this program can only use the system calls it needs. It speaks to everybody in the network, so whoever
//! takes it over should not reach more of the kernel than that, and start no other program.

#[cfg(not(all(target_os = "linux", target_arch = "arm")))]
pub fn close() {}

#[cfg(all(target_os = "linux", target_arch = "arm"))]
pub fn close() {
    if let Err(e) = arm::close() {
        eprintln!("airplay: system calls not restricted: {e}");
    }
}

#[cfg(all(target_os = "linux", target_arch = "arm"))]
mod arm {
    use libc::*;

    const ARCH: u32 = 0x4000_0028; // AUDIT_ARCH_ARM
    const SET_TLS: c_long = 0xf0005;
    const CACHEFLUSH: c_long = 0xf0002;
    // the calls with 64-bit times, by number: not all are in the library
    const TIME64: [c_long; 8] = [403, 406, 407, 412, 413, 414, 417, 422];

    #[rustfmt::skip]
    const ALLOWED: &[c_long] = &[
        SYS_read, SYS_write, SYS_readv, SYS_writev, SYS_close, SYS_open, SYS_openat, SYS_fcntl64, SYS_ioctl, SYS__llseek, SYS_lseek,
        SYS_fstat64, SYS_stat64, SYS_fstatat64, SYS_statx,
        SYS_poll, SYS_ppoll, SYS_epoll_create1, SYS_epoll_ctl, SYS_epoll_wait, SYS_epoll_pwait, SYS_eventfd2, SYS_pipe2,
        SYS_futex, SYS_set_robust_list, SYS_set_tid_address, SYS_sched_yield, SYS_sched_getaffinity, SYS_membarrier,
        SYS_clock_gettime, SYS_clock_getres, SYS_clock_nanosleep, SYS_nanosleep, SYS_gettimeofday,
        SYS_socket, SYS_socketpair, SYS_bind, SYS_listen, SYS_accept, SYS_accept4, SYS_connect, SYS_shutdown, SYS_getsockname,
        SYS_getpeername, SYS_setsockopt, SYS_getsockopt, SYS_send, SYS_sendto, SYS_sendmsg, SYS_sendmmsg, SYS_recv, SYS_recvfrom,
        SYS_recvmsg, SYS_recvmmsg,
        SYS_mmap2, SYS_munmap, SYS_mprotect, SYS_mremap, SYS_madvise, SYS_brk,
        SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn, SYS_sigreturn, SYS_sigaltstack, SYS_restart_syscall, SYS_tgkill, SYS_tkill,
        SYS_getpid, SYS_gettid, SYS_getuid32, SYS_getrandom, SYS_uname, SYS_exit, SYS_exit_group, SET_TLS, CACHEFLUSH,
    ];

    fn op(code: u32, k: u32, jt: u8, jf: u8) -> sock_filter {
        sock_filter { code: code as u16, jt, jf, k }
    }

    /// A refused call: say which one, and answer "no such call".
    extern "C" fn refused(_: c_int, info: *mut siginfo_t, context: *mut c_void) {
        unsafe {
            let number = *(info as *const u32).add(4); // si_call_addr, si_syscall
            let mut text = *b"airplay: refused system call       \n";
            let mut n = number;
            for at in (29..35).rev() {
                text[at] = b'0' + (n % 10) as u8;
                n /= 10;
            }
            write(2, text.as_ptr().cast(), text.len());
            (*(context as *mut ucontext_t)).uc_mcontext.arm_r0 = -ENOSYS as c_ulong;
        }
    }

    pub fn close() -> std::io::Result<()> {
        const LOAD: u32 = BPF_LD | BPF_W | BPF_ABS;
        const EQUAL: u32 = BPF_JMP | BPF_JEQ | BPF_K;
        const ANY_BIT: u32 = BPF_JMP | BPF_JSET | BPF_K;
        const RETURN: u32 = BPF_RET | BPF_K;
        let mut f = vec![
            op(LOAD, 4, 0, 0), // architecture
            op(EQUAL, ARCH, 1, 0),
            op(RETURN, SECCOMP_RET_KILL_PROCESS, 0, 0),
            op(LOAD, 0, 0, 0), // number
            op(EQUAL, SYS_clone as u32, 0, 4), // only for threads
            op(LOAD, 16, 0, 0),
            op(ANY_BIT, CLONE_THREAD as u32, 0, 1),
            op(RETURN, SECCOMP_RET_ALLOW, 0, 0),
            op(RETURN, SECCOMP_RET_TRAP, 0, 0),
            op(EQUAL, SYS_prctl as u32, 0, 4), // only for names of threads
            op(LOAD, 16, 0, 0),
            op(EQUAL, PR_SET_NAME as u32, 0, 1),
            op(RETURN, SECCOMP_RET_ALLOW, 0, 0),
            op(RETURN, SECCOMP_RET_TRAP, 0, 0),
        ];
        for n in ALLOWED.iter().chain(&TIME64) {
            f.push(op(EQUAL, *n as u32, 0, 1));
            f.push(op(RETURN, SECCOMP_RET_ALLOW, 0, 0));
        }
        f.push(op(RETURN, SECCOMP_RET_TRAP, 0, 0));
        let program = sock_fprog { len: f.len() as u16, filter: f.as_mut_ptr() };
        unsafe {
            let mut a: sigaction = std::mem::zeroed();
            a.sa_sigaction = refused as *const () as usize;
            a.sa_flags = SA_SIGINFO;
            if sigaction(SIGSYS, &a, std::ptr::null_mut()) != 0
                || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0
                || syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &program) != 0
            {
                return Err(std::io::Error::last_os_error());
            }
        }
        Ok(())
    }
}
