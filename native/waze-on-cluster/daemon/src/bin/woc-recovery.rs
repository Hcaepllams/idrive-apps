// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/// `woc-recovery` is boot recovery's watcher, `woc-recovery boot carplay|aapd`
/// a boot step. `woc-recovery --check watch|boot` prints the mode and exits 0:
/// the units run a mode of the binary only once it runs on the unit and
/// knows that mode, and the JavaScript otherwise. Any other arguments exit 2.
fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let a: Vec<&str> = args.iter().map(|s| s.as_str()).collect();
    match a[..] {
        [] => woc_daemon::watcher::main(),
        ["--check", m @ ("watch" | "boot")] => {
            println!("{}", m);
            std::process::exit(0)
        }
        ["boot"] => woc_daemon::boot::main(None),
        ["boot", name] => woc_daemon::boot::main(Some(name.to_string())),
        _ => {
            eprintln!("usage: woc-recovery [boot carplay|aapd] | --check watch|boot");
            std::process::exit(2)
        }
    }
}
