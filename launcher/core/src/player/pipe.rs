//! One signer per game launch. Desktop uses inherited pipes. Android's :game
//! process connects through a Unix socket under the app's private config folder.

use super::account::now;
use super::Device;
use crate::online::OnlineGame;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, Weak};
use std::time::Instant;

type Prompt = Box<dyn Fn(String, Box<dyn FnOnce(bool) + Send>) + Send>;

pub const SIGNER_ENV: &str = "OPENRAC_SIGNER";
pub const REQUEST: &str = "openrac-sign ";

pub struct GameSigner {
    device: Weak<Device>,
    game: OnlineGame,
    pub(super) vault: std::path::PathBuf,
    social: Arc<crate::social::Shared>,
    install: String,
    replace: bool,
    last_game: Option<String>,
    prompt: Option<Prompt>,
    visibility: Option<Arc<dyn Fn(bool) + Send + Sync>>,
    busy: Arc<AtomicBool>,
    approved: Arc<Mutex<Option<(String, Instant)>>>,
}

impl GameSigner {
    pub(super) fn new(device: Weak<Device>, install: &str, replace: bool, social: Arc<crate::social::Shared>) -> Self {
        Self {
            device,
            game: OnlineGame::default(),
            vault: Default::default(),
            social,
            install: install.to_owned(),
            replace,
            last_game: None,
            prompt: None,
            visibility: None,
            busy: Arc::default(),
            approved: Arc::default(),
        }
    }

    /// The game it signs for: Up Your Arsenal unless this says another.
    pub fn with_game(mut self, game: OnlineGame) -> Self {
        self.game = game;
        self
    }

    /// The game can ask the launcher to show a dialog. Only its user can consent.
    pub fn with_prompt(mut self, prompt: impl Fn(String, Box<dyn FnOnce(bool) + Send>) + Send + 'static) -> Self {
        self.prompt = Some(Box::new(prompt));
        self
    }

    /// Apply the same presence preference to chat integrations after an in-game change.
    pub fn with_visibility(mut self, apply: impl Fn(bool) + Send + Sync + 'static) -> Self {
        self.visibility = Some(Arc::new(apply));
        self
    }

    /// A timed-out social request can still be at the hub when the game needs a login proof.
    /// Only social replies carry tickets. Keep one remote request in flight and sign locally.
    pub(crate) fn dispatch(&mut self, line: &str, reply: impl FnOnce(String) + Send + 'static) {
        let Some((ticket, command)) = social_request(line) else {
            return reply(self.answer(line));
        };
        if crate::social::local(command) {
            return reply(self.answer(line));
        }
        if self.busy.swap(true, Ordering::AcqRel) {
            return reply(format!("social {ticket} refused"));
        }
        let answer = self.social_reply(ticket, command);
        let busy = self.busy.clone();
        std::thread::spawn(move || {
            let response = answer();
            busy.store(false, Ordering::Release);
            reply(response);
        });
    }

    fn social_reply(&self, ticket: u32, command: &str) -> impl FnOnce() -> String + Send + 'static {
        let (device, social, game) = (self.device.clone(), self.social.clone(), self.game);
        let (visibility, command) = (self.visibility.clone(), command.to_owned());
        move || {
            let response = social.game(&device, &command, game).unwrap_or_else(|| "refused".into());
            if command.starts_with("change2 visible ") && device.strong_count() != 0 {
                if let Some(update) = visibility {
                    update(social.visible() && response.starts_with("ok "));
                }
            }
            format!("social {ticket} {response}")
        }
    }

    pub fn answer(&mut self, line: &str) -> String {
        self.try_answer(line).unwrap_or_else(|| "refused".into())
    }

    fn try_answer(&mut self, line: &str) -> Option<String> {
        let (role, challenge) = line.strip_prefix(REQUEST)?.split_once(' ')?;
        if role == "SOCIAL" {
            let (ticket, command) = social_request(line)?;
            return Some(self.social_reply(ticket, command)());
        }
        let device = self.device.upgrade()?;
        // Only a fixed-size cosmetic record can cross this pipe. The device never exports the key.
        // Only Up Your Arsenal has one.
        if role == "CAREER" && self.game == OnlineGame::Rac3 && !self.vault.as_os_str().is_empty() {
            let reply = device.career(&self.vault, challenge).ok()?;
            if reply == "saved" {
                std::fs::write(device.career_path(&self.vault).with_extension("pending"), []).ok()?;
            }
            return Some(reply);
        }
        if role == "CONFLICT" && challenge == "GAME" {
            let peer = self.last_game.take()?;
            let approved = self.approved.clone();
            self.prompt.as_ref()?(
                peer[..8].to_uppercase(),
                Box::new(move |yes| {
                    if let Ok(mut slot) = approved.lock() {
                        *slot = yes.then(|| (peer, Instant::now()));
                    }
                }),
            );
            return Some("asked".into());
        }
        let peer = challenge.split(':').nth(2)?;
        let mut approved = self.approved.lock().ok()?;
        let replace = role == "GAME"
            && (self.replace || approved.as_ref().is_some_and(|(key, at)| key == peer && at.elapsed().as_secs() < 60));
        let proof = device.answer(role, challenge, &self.install, replace, now()).ok()?;
        if role == "GAME" {
            self.last_game = Some(peer.to_owned());
            if replace {
                self.replace = false;
                *approved = None;
            }
        }
        Some(proof)
    }

    #[cfg(target_os = "android")]
    pub fn listen(mut self, file: &std::path::Path) -> super::Result<String> {
        use std::io::{BufRead, BufReader, Read, Write};
        use std::os::unix::net::UnixListener;
        use std::sync::atomic::{AtomicUsize, Ordering};
        use std::time::Duration;

        static GENERATION: AtomicUsize = AtomicUsize::new(0);
        let socket = file.with_file_name(format!("play-{}", hex::encode(super::random::<8>()?)));
        let listener = UnixListener::bind(&socket).map_err(|_| "Could not start the game signer.")?;
        listener.set_nonblocking(true).map_err(|_| "Could not start the game signer.")?;
        let path = socket.to_string_lossy().into_owned();
        let generation = GENERATION.fetch_add(1, Ordering::SeqCst) + 1;
        std::thread::spawn(move || {
            while self.device.strong_count() != 0 && GENERATION.load(Ordering::SeqCst) == generation {
                match listener.accept() {
                    Ok((mut stream, _)) => {
                        let timeout = Some(Duration::from_secs(2));
                        if stream.set_read_timeout(timeout).is_err() || stream.set_write_timeout(timeout).is_err() {
                            continue;
                        }
                        let mut line = String::new();
                        let mut reader = BufReader::new((&stream).take(1280));
                        if reader.read_line(&mut line).is_ok() && line.ends_with('\n') {
                            self.dispatch(line.trim_end(), move |answer| {
                                let _ = writeln!(stream, "{answer}");
                            });
                        }
                    }
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                        std::thread::sleep(Duration::from_millis(50))
                    }
                    _ => break,
                }
            }
            let _ = std::fs::remove_file(socket);
        });
        Ok(path)
    }
}

fn social_request(line: &str) -> Option<(u32, &str)> {
    let (ticket, command) = line.strip_prefix(REQUEST)?.strip_prefix("SOCIAL ")?.split_once(' ')?;
    if command.len() > 1200 || !command.bytes().all(|b| b == b' ' || b.is_ascii_alphanumeric()) {
        return None;
    }
    Some((ticket.parse().ok()?, command))
}
