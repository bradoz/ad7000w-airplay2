// Calls that Linux 2.6.24 lacks go through zd1-compat's replacements.
fn main() {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("musl") {
        for f in ["syscall", "epoll_create1", "eventfd"] {
            println!("cargo:rustc-link-arg-bins=-Wl,--wrap={f}");
        }
    }
}
