use serde::Serialize;
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::{mpsc, Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};
use tauri::{AppHandle, Manager};

#[derive(Clone, Default)]
pub struct OverlayManager {
    inner: Arc<Mutex<OverlayManagerInner>>,
}

#[derive(Default)]
struct OverlayManagerInner {
    active: Option<OverlayProcess>,
    /// Game process that currently has the in-game client (aqua_bedrock.dll) loaded.
    injected_pid: Option<u32>,
    last_message: String,
}

struct OverlayProcess {
    child: Child,
    game_pid: u32,
    window_handle: u64,
}

#[derive(Debug, Serialize)]
pub struct OverlayStatus {
    pub active: bool,
    pub game_pid: Option<u32>,
    pub message: String,
}

#[derive(Debug, Serialize)]
pub struct OverlayStartResult {
    pub game_pid: u32,
    pub already_active: bool,
}

impl OverlayManager {
    pub fn start(
        &self,
        app: &AppHandle,
        game_pid: u32,
        game_window_handle: Option<u64>,
        identity: &crate::installations::GdkProcessIdentity,
    ) -> Result<OverlayStartResult, String> {
        if game_pid == 0 || identity.executable_path.trim().is_empty() {
            return Err("The validated Minecraft process identity is required.".to_string());
        }

        // Preferred path: load the in-game client straight into Minecraft. The companion
        // overlay host below is only the fallback when the in-game client was not built.
        if let Some((injector_path, dll_path)) = resolve_in_game_client(app) {
            return self.inject_in_game_client(&injector_path, &dll_path, game_pid, identity);
        }

        let host_path = resolve_overlay_host(app)?;
        let launcher_path = std::env::current_exe()
            .map_err(|error| format!("Unable to identify the Aqua launcher executable: {error}"))?;
        let mut inner = self
            .inner
            .lock()
            .map_err(|_| "The Aqua overlay manager is unavailable.".to_string())?;

        if let Some(active) = inner.active.as_mut() {
            if active
                .child
                .try_wait()
                .map_err(|error| {
                    format!("Unable to query the existing Aqua overlay process: {error}")
                })?
                .is_none()
            {
                if active.game_pid == game_pid {
                    return Ok(OverlayStartResult {
                        game_pid,
                        already_active: true,
                    });
                }
                stop_active(&mut inner.active)?;
            } else {
                inner.active = None;
            }
        }

        let mut child = Command::new(&host_path)
            .arg("--overlay")
            .arg("--pid")
            .arg(game_pid.to_string())
            .arg("--hwnd")
            .arg(game_window_handle.unwrap_or(0).to_string())
            .arg("--image")
            .arg(&identity.executable_path)
            .arg("--package-family")
            .arg(&identity.package_family_name)
            .arg("--package-name")
            .arg(&identity.package_name)
            .arg("--package-version")
            .arg(&identity.package_version)
            .arg("--parent-pid")
            .arg(std::process::id().to_string())
            .arg("--parent-image")
            .arg(&launcher_path)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .spawn()
            .map_err(|error| {
                format!(
                    "Unable to start the Aqua companion overlay host at {}: {error}",
                    host_path.display()
                )
            })?;

        let Some(stdout) = child.stdout.take() else {
            let error = cleanup_startup_child(
                &mut child,
                "The Aqua overlay host did not provide a startup channel.".to_string(),
            );
            inner.last_message = error.clone();
            return Err(error);
        };
        let (sender, receiver) = mpsc::channel();
        thread::spawn(move || {
            let mut reader = BufReader::new(stdout);
            loop {
                let mut line = Vec::new();
                match reader.read_until(b'\n', &mut line) {
                    Ok(0) => {
                        let _ = sender.send(Err(
                            "The Aqua overlay host exited before reporting attachment.".to_string(),
                        ));
                        return;
                    }
                    Ok(_) if line.len() > 4096 => {
                        let _ = sender.send(Err(
                            "The Aqua overlay host returned an oversized status message."
                                .to_string(),
                        ));
                        return;
                    }
                    Ok(_) => {
                        let status = String::from_utf8_lossy(&line).trim().to_string();
                        if status == "WAITING_FOR_GAME_WINDOW" {
                            continue;
                        }
                        let _ = sender.send(Ok(status));
                        return;
                    }
                    Err(error) => {
                        let _ = sender.send(Err(format!(
                            "Unable to read the Aqua overlay startup status: {error}"
                        )));
                        return;
                    }
                }
            }
        });

        let startup_status = match receiver.recv_timeout(Duration::from_secs(40)) {
            Ok(Ok(status)) => status,
            Ok(Err(error)) => {
                let error = cleanup_startup_child(&mut child, error);
                inner.last_message = error.clone();
                return Err(error);
            }
            Err(mpsc::RecvTimeoutError::Timeout) => {
                let error = cleanup_startup_child(
                    &mut child,
                    "The Aqua overlay did not attach within 40 seconds.".to_string(),
                );
                inner.last_message = error.clone();
                return Err(error);
            }
            Err(mpsc::RecvTimeoutError::Disconnected) => {
                let error = cleanup_startup_child(
                    &mut child,
                    "The Aqua overlay startup channel was disconnected.".to_string(),
                );
                inner.last_message = error.clone();
                return Err(error);
            }
        };

        let window_handle = if let Some(value) = startup_status.strip_prefix("READY:") {
            match value.parse::<u64>() {
                Ok(handle) => handle,
                Err(parse_error) => {
                    let error = cleanup_startup_child(
                        &mut child,
                        format!(
                            "The Aqua overlay returned an invalid window handle: {parse_error}"
                        ),
                    );
                    inner.last_message = error.clone();
                    return Err(error);
                }
            }
        } else if let Some(message) = startup_status.strip_prefix("ERROR:") {
            let error = cleanup_startup_child(&mut child, message.to_string());
            inner.last_message = error.clone();
            return Err(error);
        } else {
            let error = cleanup_startup_child(
                &mut child,
                format!("The Aqua overlay returned an unexpected status: {startup_status}"),
            );
            inner.last_message = error.clone();
            return Err(error);
        };

        inner.last_message = "Aqua companion overlay attached to Minecraft.".to_string();
        inner.active = Some(OverlayProcess {
            child,
            game_pid,
            window_handle,
        });
        Ok(OverlayStartResult {
            game_pid,
            already_active: false,
        })
    }

    fn inject_in_game_client(
        &self,
        injector_path: &Path,
        dll_path: &Path,
        game_pid: u32,
        identity: &crate::installations::GdkProcessIdentity,
    ) -> Result<OverlayStartResult, String> {
        let mut command = Command::new(injector_path);
        command
            .arg("--pid")
            .arg(game_pid.to_string())
            .arg("--image")
            .arg(&identity.executable_path)
            .arg("--dll")
            .arg(dll_path)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::null());
        #[cfg(target_os = "windows")]
        {
            use std::os::windows::process::CommandExt;
            // CREATE_NO_WINDOW
            command.creation_flags(0x0800_0000);
        }
        let output = command.output().map_err(|error| {
            format!(
                "Unable to run the Aqua injector at {}: {error}",
                injector_path.display()
            )
        })?;
        let status = String::from_utf8_lossy(&output.stdout).trim().to_string();

        let mut inner = self
            .inner
            .lock()
            .map_err(|_| "The Aqua overlay manager is unavailable.".to_string())?;
        match status.as_str() {
            "OK" | "ALREADY_LOADED" => {
                inner.injected_pid = Some(game_pid);
                inner.last_message = "Aqua is running inside Minecraft.".to_string();
                Ok(OverlayStartResult {
                    game_pid,
                    already_active: status == "ALREADY_LOADED",
                })
            }
            other => {
                let message = other
                    .strip_prefix("ERROR:")
                    .map(|reason| reason.trim().to_string())
                    .filter(|reason| !reason.is_empty())
                    .unwrap_or_else(|| "The Aqua injector did not report a result.".to_string());
                inner.last_message = message.clone();
                Err(message)
            }
        }
    }

    pub fn status(&self) -> Result<OverlayStatus, String> {
        let mut inner = self
            .inner
            .lock()
            .map_err(|_| "The Aqua overlay manager is unavailable.".to_string())?;
        if let Some(active) = inner.active.as_mut() {
            if let Some(exit_status) = active
                .child
                .try_wait()
                .map_err(|error| format!("Unable to query the Aqua overlay process: {error}"))?
            {
                inner.last_message = format!(
                    "The Aqua overlay host exited{}.",
                    exit_status
                        .code()
                        .map(|code| format!(" with code {code}"))
                        .unwrap_or_default()
                );
                inner.active = None;
            }
        }

        if let Some(injected_pid) = inner.injected_pid {
            // The injected client lives and dies with the game process.
            match crate::game::is_game_running() {
                Ok(Some(pid)) if pid == injected_pid => {
                    return Ok(OverlayStatus {
                        active: true,
                        game_pid: Some(injected_pid),
                        message: inner.last_message.clone(),
                    });
                }
                Ok(_) => {
                    inner.injected_pid = None;
                    inner.last_message = "Minecraft closed; the Aqua client unloaded with it.".to_string();
                }
                Err(_) => {
                    // Could not query; keep the last known state rather than flapping.
                    return Ok(OverlayStatus {
                        active: true,
                        game_pid: Some(injected_pid),
                        message: inner.last_message.clone(),
                    });
                }
            }
        }

        if let Some(active) = inner.active.as_ref() {
            Ok(OverlayStatus {
                active: true,
                game_pid: Some(active.game_pid),
                message: inner.last_message.clone(),
            })
        } else {
            Ok(OverlayStatus {
                active: false,
                game_pid: None,
                message: if inner.last_message.is_empty() {
                    "No Aqua overlay host is active.".to_string()
                } else {
                    inner.last_message.clone()
                },
            })
        }
    }

    pub fn stop(&self) -> Result<(), String> {
        let mut inner = self
            .inner
            .lock()
            .map_err(|_| "The Aqua overlay manager is unavailable.".to_string())?;
        stop_active(&mut inner.active)?;
        if inner.injected_pid.take().is_some() {
            // The injected client unloads when Minecraft exits; it is not ejected live.
            inner.last_message = "Aqua will unload when Minecraft closes.".to_string();
        } else {
            inner.last_message = "The Aqua overlay was stopped.".to_string();
        }
        Ok(())
    }
}

fn stop_active(active: &mut Option<OverlayProcess>) -> Result<(), String> {
    let Some(mut process) = active.take() else {
        return Ok(());
    };

    #[cfg(target_os = "windows")]
    {
        use std::ffi::c_void;
        use windows::Win32::Foundation::{HWND, LPARAM, WPARAM};
        use windows::Win32::UI::WindowsAndMessaging::{PostMessageW, WM_CLOSE};
        let window = HWND(process.window_handle as *mut c_void);
        let _ = unsafe { PostMessageW(window, WM_CLOSE, WPARAM(0), LPARAM(0)) };
    }

    let deadline = Instant::now() + Duration::from_secs(2);
    loop {
        match process.child.try_wait() {
            Ok(Some(_)) => return Ok(()),
            Ok(None) => {}
            Err(error) => {
                let cleanup = terminate_child(&mut process.child);
                return match cleanup {
                    Ok(()) => Err(format!(
                        "Aqua overlay status query failed during stop ({error}); the host was terminated."
                    )),
                    Err(cleanup_error) => Err(format!(
                        "Aqua overlay status query failed during stop ({error}); {cleanup_error}"
                    )),
                };
            }
        }
        if Instant::now() >= deadline {
            return terminate_child(&mut process.child);
        }
        thread::sleep(Duration::from_millis(50));
    }
}

fn terminate_child(child: &mut Child) -> Result<(), String> {
    if let Err(kill_error) = child.kill() {
        if child
            .try_wait()
            .map_err(|error| {
                format!("Unable to query the Aqua overlay host after stop failed: {error}")
            })?
            .is_some()
        {
            return Ok(());
        }
        return Err(format!(
            "Unable to terminate the Aqua overlay host: {kill_error}"
        ));
    }
    child
        .wait()
        .map(|_| ())
        .map_err(|error| format!("Unable to wait for the Aqua overlay host to exit: {error}"))
}

fn cleanup_startup_child(child: &mut Child, message: String) -> String {
    match terminate_child(child) {
        Ok(()) => message,
        Err(cleanup_error) => format!("{message} {cleanup_error}"),
    }
}

fn resolve_overlay_host(app: &AppHandle) -> Result<PathBuf, String> {
    #[cfg(target_os = "windows")]
    {
        let development_path = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("native")
            .join("dist")
            .join("aqua_ui_harness.exe");
        if development_path.is_file() {
            return Ok(development_path);
        }

        let resource_path = app
            .path()
            .resource_dir()
            .map_err(|error| {
                format!("Unable to locate the packaged Aqua overlay resources: {error}")
            })?
            .join("dist")
            .join("aqua_ui_harness.exe");
        if resource_path.is_file() {
            return Ok(resource_path);
        }
        Err(
            "The Aqua overlay host is not built or packaged. Rebuild the native Windows targets."
                .to_string(),
        )
    }

    #[cfg(not(target_os = "windows"))]
    {
        let _ = app;
        Err("The Aqua companion overlay is only supported on Windows.".to_string())
    }
}

/// Locates `aqua_injector.exe` and `aqua_bedrock.dll` (built together into native/dist).
fn resolve_in_game_client(app: &AppHandle) -> Option<(PathBuf, PathBuf)> {
    #[cfg(target_os = "windows")]
    {
        let development = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("native")
            .join("dist");
        let packaged = app
            .path()
            .resource_dir()
            .ok()
            .map(|directory| directory.join("dist"));
        for directory in std::iter::once(development).chain(packaged) {
            let injector = directory.join("aqua_injector.exe");
            let dll = directory.join("aqua_bedrock.dll");
            if injector.is_file() && dll.is_file() {
                return Some((injector, dll));
            }
        }
        None
    }

    #[cfg(not(target_os = "windows"))]
    {
        let _ = app;
        None
    }
}
