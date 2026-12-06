// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/// `woc-journal` follows the journal, `woc-journal keep <why>` keeps its
/// newest lines. `woc-journal --check follow|keep` prints the mode and exits
/// 0: the units run a mode of the binary only once it runs on the unit and
/// knows that mode, and the JavaScript otherwise. Any other arguments exit 2.
fn main() {
    let mut args = std::env::args().skip(1);
    if args.next().as_deref() == Some("--check") {
        match (args.next().as_deref(), args.next()) {
            (Some(m @ ("follow" | "keep")), None) => {
                println!("{}", m);
                std::process::exit(0)
            }
            _ => {
                eprintln!("usage: woc-journal --check follow|keep");
                std::process::exit(2)
            }
        }
    }
    woc_daemon::keeper::main()
}
