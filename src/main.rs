#![windows_subsystem = "windows"]
//! LightEMU runs the Samsung Galaxy Light (SGH-T399) firmware on a PC.
mod answers;
mod gui;
mod phone;
mod setup;
mod sms;

use phone::Phone;
use lightemu_core::{Progress, Res};
use std::{path::Path, time::{Duration, Instant}};

const USAGE: &str = "LightEMU: run without arguments for the window, or\n  \
    lightemu import <firmware.zip | .tar.md5> [--download]\n  \
               --download fetches what is missing from Google, and says that you agree to\n  \
               the Android SDK licence: https://developer.android.com/studio/terms\n  \
    lightemu run [--headless] [--put <file>] [--shot <file.png>] [--seconds <n>]\n  \
    lightemu reset     erase the phone's data";

fn command_line(args: &[String]) -> Res<()> {
    let phone = Phone::locate()?;
    let after = |f: &str| args.iter().position(|a| a == f).and_then(|i| args.get(i + 1));
    match args[0].as_str() {
        "import" => {
            phone.import(Path::new(args.get(1).ok_or(USAGE)?), args.iter().any(|a| a == "--download"), &Progress::default())?;
            println!("Imported {}", phone.build());
        }
        "reset" => { phone.reset()?; println!("The phone is empty again."); }
        "run" => {
            if !phone.installed() { return Err("import a firmware first".into()); }
            let has = |f: &str| args.iter().any(|a| a == f);
            let limit = after("--seconds").map(|s| s.parse()).transpose()?.map(Duration::from_secs);
            let began = Instant::now();
            let mut run = phone.start(!has("--headless"))?;
            let remote = run.remote();
            let mut up = false;
            while run.alive() && limit.is_none_or(|l| began.elapsed() < l) {
                if !up && remote.booted() {
                    up = true;
                    println!("Started in {} s", began.elapsed().as_secs());
                }
                std::thread::sleep(Duration::from_millis(500));
            }
            if !run.alive() && !up { return Err(format!("the engine quit: see {}", phone.log().display()).into()); }
            if let Some(f) = after("--put") {
                let (n, problem) = remote.files(&[f.into()], &Progress::default())?;
                println!("{n} files put into the phone's Download folder. {}", problem.unwrap_or_default());
            }
            if let Some(f) = after("--shot") { remote.screenshot(Path::new(f))?; }
            run.stop();
            if !up { return Err("the phone did not finish starting in time".into()); }
        }
        _ => return Err(USAGE.into()),
    }
    Ok(())
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.is_empty() { return gui::run(); }
    // A windowed program has no console of its own; borrow the caller's.
    #[cfg(windows)]
    unsafe {
        unsafe extern "system" { fn AttachConsole(pid: u32) -> i32; }
        AttachConsole(u32::MAX);
    }
    if let Err(e) = command_line(&args) {
        eprintln!("{e}");
        std::process::exit(1);
    }
}
