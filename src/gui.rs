use crate::{phone::{Modem, Phone, Running}, setup, sms};
use lightemu_core::{Progress, Res};
use eframe::egui::{self, Color32, RichText};
use std::{path::PathBuf, sync::mpsc::{channel, Receiver}, thread, time::{Duration, Instant}};

/// A background job: it reports a line to show when done.
struct Job { done: Receiver<Res<String>>, progress: Option<Progress> }

/// What the user is typing for a call or text.
#[derive(Default)]
struct Form { open: Option<Kind>, number: String, from: String, text: String, wrong: Option<&'static str> }

#[derive(Clone, Copy, PartialEq)]
enum Kind { Call, Text }

struct App {
    phone: Phone,
    running: Option<Running>,
    started: Instant,
    up: bool,
    boot: Option<Receiver<bool>>,
    job: Option<Job>,
    note: Option<(bool, String)>,
    form: Form,
    confirm_reset: bool,
    /// Before the phone is set up: the firmware, and whether Google's files are to be fetched. None: still looking.
    firmware: Option<PathBuf>,
    download: Option<bool>,
    looking: Option<Receiver<bool>>,
    /// The phone is there, but is to get other firmware.
    renew: bool,
}

pub fn run() {
    let opts = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_inner_size([430.0, 460.0]).with_resizable(false),
        ..Default::default()
    };
    let phone = Phone::locate();
    let r = eframe::run_native("LightEMU", opts, Box::new(move |_| Ok(Box::new(App {
        phone: phone?, running: None, started: Instant::now(), up: false, boot: None, job: None,
        note: None, form: Form::default(), confirm_reset: false,
        firmware: None, download: None, looking: None, renew: false,
    }))));
    if let Err(e) = r {
        rfd::MessageDialog::new().set_level(rfd::MessageLevel::Error).set_title("LightEMU").set_description(e.to_string()).show();
    }
}

impl App {
    fn spawn(&mut self, progress: Option<Progress>, f: impl FnOnce() -> Res<String> + Send + 'static) {
        let (tx, done) = channel();
        thread::spawn(move || { let _ = tx.send(f()); });
        self.note = None;
        self.job = Some(Job { done, progress });
    }

    fn import(&mut self, package: PathBuf) {
        let (phone, p, download) = (self.phone.clone(), Progress::default(), self.download == Some(true));
        self.look(); // for the next time
        self.spawn(Some(p.clone()), move || {
            phone.import(&package, download, &p)?;
            Ok(format!("{} is ready. Press \"Turn on\".", phone.build()))
        });
    }

    /// Looks for the firmware and Google's packages.
    fn look(&mut self) {
        if self.firmware.as_ref().is_none_or(|f| !f.is_file()) { self.firmware = self.phone.found_package(); }
        let (phone, (tx, rx)) = (self.phone.clone(), channel());
        thread::spawn(move || { let _ = tx.send(phone.needs_google()); });
        self.looking = Some(rx);
    }

    /// The first screen: one button does it all once the firmware is known.
    fn first(&mut self, ui: &mut egui::Ui, frame: &eframe::Frame) {
        if self.looking.is_none() { self.look(); }
        if let Some(n) = self.looking.as_ref().and_then(|l| l.try_recv().ok()) { self.download = Some(n); }
        if let Some(f) = ui.input(|i| i.raw.dropped_files.iter().next().map(|f| f.path().to_path_buf())) { self.firmware = Some(f); }

        ui.label(RichText::new("1.  Samsung's firmware").size(16.0));
        match &self.firmware {
            Some(f) => { ui.label(RichText::new(f.file_name().unwrap_or_default().to_string_lossy()).size(12.5)); }
            None => { ui.label(RichText::new("The package for the SGH-T399, a .zip or .tar.md5 file of about 0.9 GB. LightEMU finds it in \
                your Downloads. You can also drop it here.").size(12.5)); }
        }
        if ui.button(if self.firmware.is_some() { "Choose another file…" } else { "Choose the file…" }).clicked() && let Some(f) = pick(frame) {
            self.firmware = Some(f);
        }
        ui.add_space(12.0);
        ui.label(RichText::new("2.  Google's Android 4.2").size(16.0));
        match self.download {
            None => { ui.label(RichText::new("Looking…").size(12.5)); }
            Some(false) => { ui.label(RichText::new("Already here.").size(12.5)); }
            Some(true) => {
                ui.label(RichText::new("Drivers, a kernel and adb: 133 MB from dl.google.com, fetched for you. By pressing \"Download and \
                    set up\" you agree to Google's Android SDK licence.").size(12.5));
                ui.hyperlink_to(RichText::new("Read the licence").size(12.5), setup::LICENCE);
            }
        }
        ui.add_space(14.0);
        let go = egui::Button::new(RichText::new(if self.download == Some(true) { "Download and set up" } else { "Set up" }).size(18.0));
        let ready = self.firmware.is_some() && self.download.is_some();
        if ui.add_enabled_ui(ready, |ui| ui.add_sized([210.0, 40.0], go)).inner.clicked() && let Some(f) = self.firmware.clone() { self.import(f); }
        ui.label(RichText::new("This needs 5 GB of space while it runs.").size(12.5));
        if self.renew {
            ui.label(RichText::new("Your apps, settings and files on the phone stay.").size(12.5));
            if ui.button("Back").clicked() { self.renew = false; }
        }
    }

    fn start(&mut self) {
        self.note = None;
        match self.phone.start(true) {
            Ok(r) => {
                let (remote, (tx, rx)) = (r.remote(), channel());
                thread::spawn(move || loop {
                    let up = remote.booted();
                    // The receiver goes away when the phone stops.
                    if tx.send(up).is_err() || up { return; }
                    thread::sleep(Duration::from_secs(1));
                });
                (self.running, self.boot, self.up, self.started) = (Some(r), Some(rx), false, Instant::now());
            }
            Err(e) => self.note = Some((false, e.to_string())),
        }
    }

    fn stop(&mut self) {
        if let Some(mut r) = self.running.take() {
            (self.boot, self.form.open) = (None, None);
            self.spawn(None, move || { r.stop(); Ok("The phone is off.".into()) });
        }
    }

    fn poll(&mut self) {
        if self.boot.as_ref().is_some_and(|rx| rx.try_iter().any(|up| up)) { (self.up, self.boot) = (true, None); }
        if self.running.as_mut().is_some_and(|r| !r.alive()) {
            let well = self.running.as_ref().is_some_and(|r| r.went_well());
            (self.running, self.boot, self.form.open) = (None, None, None);
            self.note = Some(if well { (true, "The phone is off.".into()) }
                else { (false, format!("The phone stopped by itself. Details: {}", self.phone.log().display())) });
        }
        if let Some(r) = self.job.as_ref().and_then(|j| j.done.try_recv().ok()) {
            self.job = None;
            if r.is_ok() { self.renew = false; }
            self.note = Some(match r { Ok(s) => (true, s), Err(e) => {
                let s = e.to_string();
                let mut c = s.chars();
                (false, c.next().map_or(String::new(), |f| f.to_uppercase().chain(c).collect()))
            } });
        }
    }

    fn body(&mut self, ui: &mut egui::Ui, frame: &eframe::Frame) {
        ui.add_space(8.0);
        ui.heading(RichText::new("Galaxy Light").size(26.0));
        let build = if self.phone.installed() { self.phone.build() } else { "no firmware yet".into() };
        ui.label(RichText::new(format!("SGH-T399 · {build}")).weak());
        ui.add_space(14.0);
        let busy = self.job.is_some();

        if self.running.is_some() {
            if self.up { ui.label("The phone is on."); } else {
                ui.horizontal(|ui| {
                    ui.spinner();
                    ui.label(format!("Starting… {} s", self.started.elapsed().as_secs()));
                });
                ui.label(RichText::new("The first start takes longer, while Android prepares its apps.").weak());
            }
            ui.add_space(8.0);
            if ui.button("Turn off").clicked() { self.stop(); }
            ui.add_enabled_ui(self.up && !busy, |ui| ui.horizontal(|ui| {
                if ui.button("Install an app…").clicked()
                    && let Some(f) = dialog(frame).add_filter("Android app", &["apk"]).pick_file()
                    && let Some(r) = self.running.as_ref().map(|r| r.remote()) {
                    self.spawn(None, move || { r.install(&f)?; Ok("The app is installed.".into()) });
                }
                if ui.button("Screenshot…").clicked()
                    && let Some(f) = dialog(frame).set_file_name("galaxy-light.png").add_filter("PNG", &["png"]).save_file()
                    && let Some(r) = self.running.as_ref().map(|r| r.remote()) {
                    self.spawn(None, move || { r.screenshot(&f)?; Ok(format!("Saved {}", f.display())) });
                }
                if ui.button("Import files…").clicked()
                    && let Some(f) = dialog(frame).pick_files()
                    && let Some(r) = self.running.as_ref().map(|r| r.remote()) {
                    let p = Progress::default();
                    self.spawn(Some(p.clone()), move || {
                        let (n, problem) = r.files(&f, &p)?;
                        let s = format!("{n} of {} files are in the phone's Download folder.", f.len());
                        match problem { None => Ok(s), Some(p) => Err(format!("{p} {s}").into()) }
                    });
                }
            }));
            self.radio(ui);
            ui.add_space(10.0);
            ui.label(RichText::new("Keyboard: Home = Home, Esc = Back, F2 = Menu, F7 = Power. Right click = Back.\n\
                Hold Ctrl and drag to zoom with two fingers. Hold the power key to turn the phone off.").weak().small());
        } else {
            ui.add_enabled_ui(!busy, |ui| {
                if self.phone.installed() && !self.renew {
                    if ui.add_sized([170.0, 40.0], egui::Button::new(RichText::new("Turn on").size(18.0))).clicked() { self.start(); }
                    ui.add_space(8.0);
                    ui.horizontal(|ui| {
                        if ui.button("Import firmware…").clicked() { (self.renew, self.note) = (true, None); }
                        if !self.confirm_reset && ui.button("Factory reset…").clicked() { self.confirm_reset = true; }
                    });
                    if self.confirm_reset {
                        ui.label("Erase everything on the phone? This cannot be undone.");
                        ui.horizontal(|ui| {
                            if ui.button(RichText::new("Erase").color(Color32::from_rgb(225, 80, 80))).clicked() {
                                self.confirm_reset = false;
                                let p = self.phone.clone();
                                self.spawn(None, move || { p.reset()?; Ok("The phone is empty again.".into()) });
                            }
                            if ui.button("Keep").clicked() { self.confirm_reset = false; }
                        });
                    }
                } else {
                    self.first(ui, frame);
                }
            });
        }
        ui.add_space(12.0);
        if let Some(j) = &self.job {
            match &j.progress {
                Some(p) => { let (what, part) = p.get(); ui.label(what); ui.add(egui::ProgressBar::new(part).show_percentage()); }
                None => { ui.spinner(); }
            }
        } else if let Some((ok, s)) = &self.note {
            ui.label(RichText::new(s).color(if *ok { ui.visuals().text_color() } else { Color32::from_rgb(225, 80, 80) }));
        }
    }
}

impl App {
    /// Calls and texts that come in at the phone. Nothing leaves it.
    fn radio(&mut self, ui: &mut egui::Ui) {
        let Some(remote) = self.running.as_ref().map(|r| r.remote()) else { return };
        let modem = remote.modem();
        ui.horizontal(|ui| {
            match modem {
                Modem::Ringing => if ui.button("Stop ringing").clicked() { let _ = remote.hang_up(); },
                Modem::Busy => if ui.button("End the call from the other side").clicked() { let _ = remote.hang_up(); },
                _ => if ui.add_enabled(modem == Modem::Idle, egui::Button::new("Fake call…")).clicked() { self.form.open(Kind::Call); },
            }
            if ui.add_enabled(modem != Modem::None, egui::Button::new("Fake text…")).clicked() { self.form.open(Kind::Text); }
        });
        let Some(kind) = self.form.open else { return };
        let f = &mut self.form;
        ui.add_space(4.0);
        ui.group(|ui| {
            if kind == Kind::Call {
                ui.add(egui::TextEdit::singleline(&mut f.number).hint_text("Phone number").char_limit(30));
                ui.label(RichText::new("It rings for 30 seconds. To see a name, save the number in the phone's contacts.").weak().small());
            } else {
                ui.add(egui::TextEdit::singleline(&mut f.from).hint_text("From: a number or a name").char_limit(30));
                ui.add(egui::TextEdit::multiline(&mut f.text).hint_text("Message").desired_rows(3).char_limit(sms::LONGEST));
            }
            if let Some(w) = f.wrong { ui.label(RichText::new(w).color(Color32::from_rgb(225, 80, 80))); }
            ui.horizontal(|ui| {
                if ui.button(if kind == Kind::Call { "Call" } else { "Send" }).clicked() {
                    f.wrong = None;
                    let from = f.from.trim().to_string();
                    if kind == Kind::Call {
                        match sms::number(&f.number) {
                            Some(n) => { let _ = remote.call(&n); f.open = None; }
                            None => f.wrong = Some("Enter a phone number."),
                        }
                    } else if from.is_empty() || sms::number(&from).is_none() && from.chars().count() > sms::LONGEST_NAME {
                        f.wrong = Some("Enter a number, or a name of up to 11 characters.");
                    } else if f.text.trim().is_empty() {
                        f.wrong = Some("Enter a message.");
                    } else {
                        let _ = remote.text(&from, &f.text);
                        f.text.clear();
                        f.open = None;
                    }
                }
                if ui.button("Cancel").clicked() { f.open = None; }
            });
        });
    }
}

impl Form {
    fn open(&mut self, k: Kind) { (self.open, self.wrong) = (Some(k), None); }
}

/// A file dialog that belongs to our window, so that it opens in front of it.
fn dialog(frame: &eframe::Frame) -> rfd::FileDialog { rfd::FileDialog::new().set_parent(frame) }

fn pick(frame: &eframe::Frame) -> Option<PathBuf> {
    dialog(frame).add_filter("Samsung firmware", &["zip", "tar", "md5"]).pick_file()
}

impl eframe::App for App {
    fn ui(&mut self, ui: &mut egui::Ui, frame: &mut eframe::Frame) {
        self.poll();
        egui::CentralPanel::default().show(ui, |ui| self.body(ui, frame));
        ui.ctx().request_repaint_after(Duration::from_millis(200));
    }

    fn on_exit(&mut self) {
        if let Some(r) = &mut self.running { r.stop(); }
    }
}
