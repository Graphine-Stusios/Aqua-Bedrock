use base64::engine::general_purpose::URL_SAFE_NO_PAD;
use base64::Engine;
use keyring::Entry;
use rand::rngs::StdRng;
use rand::{RngCore, SeedableRng};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::fs;
use std::io::{Read, Write};
use std::net::TcpListener;
use std::path::PathBuf;
use std::process::Command;
use std::sync::Mutex;
use std::thread;
use std::time::{Duration, Instant};
use tauri::{AppHandle, Manager};

pub mod packs;
pub use packs::{
    import_pack, open_pack_folder, remove_pack, scan_packs, set_pack_enabled, PackImportResult,
    PackScanResult,
};

const MICROSOFT_REDIRECT_URI: &str = "http://localhost:8765/callback";
const MICROSOFT_SCOPE: &str = "User.Read offline_access profile openid email";

#[derive(Debug, Serialize, Clone, Default)]
pub struct AuthStatus {
    pub pending: bool,
    pub error: Option<String>,
}

static AUTH_STATUS: Mutex<AuthStatus> = Mutex::new(AuthStatus {
    pending: false,
    error: None,
});

#[derive(Debug, Serialize, Deserialize, Clone, Default)]
pub struct AccountState {
    pub signed_in: bool,
    pub display_name: String,
    pub email: Option<String>,
    pub gamertag: Option<String>,
    pub profile_image: Option<String>,
    pub sign_in_status: String,
}

#[derive(Debug, Serialize)]
pub struct AuthStartResult {
    pub started: bool,
    pub error: Option<String>,
}

#[derive(Debug, Serialize, Deserialize, Clone, Copy, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub enum LaunchMode {
    Vanilla,
    Aqua,
}

#[derive(Debug, Serialize)]
pub struct LaunchResult {
    pub mode: LaunchMode,
    pub launched: bool,
    pub status: String,
    pub message: String,
    pub pid: Option<u32>,
    pub path: Option<String>,
}

#[derive(Debug, Serialize)]
pub struct GameStatus {
    pub running: bool,
    pub pid: Option<u32>,
}

#[derive(Debug, Deserialize)]
struct TokenResponse {
    access_token: String,
    refresh_token: Option<String>,
    expires_in: Option<u64>,
}

#[derive(Debug, Deserialize)]
struct OAuthErrorResponse {
    error: Option<String>,
    error_description: Option<String>,
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
struct MicrosoftUser {
    display_name: Option<String>,
    user_principal_name: Option<String>,
    mail: Option<String>,
}

fn parse_tasklist_pid(output: &str) -> Result<Option<u32>, String> {
    for line in output.lines().map(str::trim) {
        let Some(row) = line.strip_prefix('"') else {
            continue;
        };
        let Some((image_name, fields)) = row.split_once("\",\"") else {
            continue;
        };
        if !matches!(
            image_name.to_ascii_lowercase().as_str(),
            "minecraft.windows.exe" | "minecraft.windows"
        ) {
            continue;
        }
        let pid = fields
            .split_once("\",")
            .map(|(pid, _)| pid)
            .unwrap_or(fields);
        return pid
            .parse::<u32>()
            .map(Some)
            .map_err(|error| format!("Windows returned an invalid Minecraft process ID: {error}"));
    }
    Ok(None)
}

#[cfg(target_os = "windows")]
fn powershell_game_pid() -> Result<Option<u32>, String> {
    let output = Command::new("powershell.exe")
        .args([
            "-NoProfile",
            "-NonInteractive",
            "-Command",
            "$ErrorActionPreference='Stop'; $process=Get-Process -Name 'Minecraft.Windows' -ErrorAction SilentlyContinue | Select-Object -First 1; if($null -ne $process){$process.Id}",
        ])
        .output()
        .map_err(|error| format!("Unable to query Minecraft's process state: {error}"))?;
    if !output.status.success() {
        return Err(format!(
            "Windows process query failed: {}",
            String::from_utf8_lossy(&output.stderr).trim()
        ));
    }
    let value = String::from_utf8_lossy(&output.stdout).trim().to_string();
    if value.is_empty() {
        Ok(None)
    } else {
        value
            .parse::<u32>()
            .map(Some)
            .map_err(|error| format!("Windows returned an invalid Minecraft process ID: {error}"))
    }
}

fn parse_game_window_handle(value: &str) -> Result<Option<u64>, String> {
    let value = value.trim();
    if value.is_empty() {
        return Ok(None);
    }
    let handle = value
        .parse::<u64>()
        .map_err(|error| format!("Windows returned an invalid Minecraft window handle: {error}"))?;
    if handle == 0 {
        Ok(None)
    } else {
        Ok(Some(handle))
    }
}

pub fn game_window_handle(process_id: u32) -> Result<Option<u64>, String> {
    if process_id == 0 {
        return Err(
            "A valid Minecraft process ID is required to locate its game window.".to_string(),
        );
    }

    #[cfg(target_os = "windows")]
    {
        let process_id = process_id.to_string();
        let output = Command::new("powershell.exe")
            .args(["-NoProfile", "-NonInteractive", "-Command"])
            .arg(format!(
                "$ErrorActionPreference='Stop'; $process=Get-Process -Id {process_id}; $process.Refresh(); $process.MainWindowHandle.ToInt64()"
            ))
            .output()
            .map_err(|error| format!("Unable to query Minecraft's game window: {error}"))?;
        if !output.status.success() {
            return Err(format!(
                "Windows could not query Minecraft's game window: {}",
                String::from_utf8_lossy(&output.stderr).trim()
            ));
        }
        parse_game_window_handle(&String::from_utf8_lossy(&output.stdout))
    }

    #[cfg(not(target_os = "windows"))]
    {
        Err("Minecraft window discovery is only supported on Windows.".to_string())
    }
}

#[cfg(target_os = "windows")]
fn tasklist_game_pid() -> Result<Option<u32>, String> {
    let output = Command::new("tasklist.exe")
        .args([
            "/FI",
            "IMAGENAME eq Minecraft.Windows.exe",
            "/FO",
            "CSV",
            "/NH",
        ])
        .output()
        .map_err(|error| format!("Unable to enumerate Windows processes: {error}"))?;
    if !output.status.success() {
        return Err(format!(
            "Windows process enumeration failed: {}",
            String::from_utf8_lossy(&output.stderr).trim()
        ));
    }
    parse_tasklist_pid(&String::from_utf8_lossy(&output.stdout))
}

pub(crate) fn is_game_running() -> Result<Option<u32>, String> {
    #[cfg(target_os = "windows")]
    {
        match powershell_game_pid() {
            Ok(pid) => Ok(pid),
            Err(query_error) => tasklist_game_pid().map_err(|fallback_error| {
                format!("{query_error}; tasklist fallback also failed: {fallback_error}")
            }),
        }
    }

    #[cfg(not(target_os = "windows"))]
    {
        Err("Minecraft process detection is only supported on Windows.".to_string())
    }
}

pub fn get_game_status() -> Result<GameStatus, String> {
    let pid = is_game_running()?;
    Ok(GameStatus {
        running: pid.is_some(),
        pid,
    })
}

static LAUNCH_LOCK: Mutex<()> = Mutex::new(());

pub fn launch_game(mode: LaunchMode, selected_path: Option<&str>) -> LaunchResult {
    let _launch_guard = match LAUNCH_LOCK.try_lock() {
        Ok(guard) => guard,
        Err(_) => {
            return LaunchResult {
                mode,
                launched: false,
                status: "Launching".to_string(),
                message: "A Minecraft launch request is already being processed.".to_string(),
                pid: None,
                path: None,
            };
        }
    };

    match is_game_running() {
        Ok(Some(pid)) => {
            return LaunchResult {
                mode,
                launched: false,
                status: "Running".to_string(),
                message: format!("Minecraft is already running (PID {}).", pid),
                pid: Some(pid),
                path: None,
            };
        }
        Ok(None) => {}
        Err(error) => {
            return LaunchResult {
                mode,
                launched: false,
                status: "Failed".to_string(),
                message: error,
                pid: None,
                path: None,
            };
        }
    }

    #[cfg(target_os = "windows")]
    {
        let target = match crate::installations::windows_activation_target(selected_path) {
            Ok(target) => target,
            Err(message) => {
                return LaunchResult {
                    mode,
                    launched: false,
                    status: if message
                        .to_ascii_lowercase()
                        .contains("minecraft installation not found")
                    {
                        "Not found".to_string()
                    } else {
                        "Failed".to_string()
                    },
                    message,
                    pid: None,
                    path: selected_path.map(str::to_owned),
                };
            }
        };
        let launch_target = format!(
            "shell:AppsFolder\\{}!{}",
            target.package_family_name, target.application_id
        );
        use windows::core::HSTRING;
        use windows::Win32::UI::Shell::ShellExecuteW;
        use windows::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;

        let result = unsafe {
            ShellExecuteW(
                None,
                &HSTRING::from("open"),
                &HSTRING::from(&launch_target),
                None,
                None,
                SW_SHOWNORMAL,
            )
        };
        let shell_code = result.0 as usize;
        if shell_code > 32 {
            return LaunchResult {
                mode,
                launched: true,
                status: "Launching".to_string(),
                message: "Windows accepted the Minecraft app activation request.".to_string(),
                pid: None,
                path: Some(target.install_location),
            };
        }

        let reason = match shell_code {
            2 => "The Minecraft app registration could not be found.",
            3 => "Windows could not find the Minecraft package location.",
            5 => "Windows denied access to the Minecraft app.",
            8 => "Windows ran out of memory while starting Minecraft.",
            26 => "Windows detected a sharing violation while starting Minecraft.",
            27 => "The Minecraft package is incomplete or invalid.",
            28 => "Windows timed out while starting Minecraft.",
            31 => "Windows has no application registered to open Minecraft.",
            32 => "A required Windows component is unavailable.",
            _ => "Windows could not activate the Minecraft package.",
        };
        LaunchResult {
            mode,
            launched: false,
            status: "Failed".to_string(),
            message: format!("{reason} (Windows activation error {shell_code})."),
            pid: None,
            path: Some(target.install_location),
        }
    }

    #[cfg(not(target_os = "windows"))]
    {
        let _ = selected_path;
        LaunchResult {
            mode,
            launched: false,
            status: "Unsupported".to_string(),
            message: "Minecraft for Windows can only be launched from Windows.".to_string(),
            pid: None,
            path: None,
        }
    }
}

fn get_keyring_entry(name: &str) -> Result<Entry, String> {
    Entry::new("aqua-bedrock", name)
        .map_err(|error| format!("Unable to open Windows Credential Manager: {error}"))
}

fn read_secure_value(name: &str) -> Result<Option<String>, String> {
    match get_keyring_entry(name)?.get_password() {
        Ok(value) => Ok(Some(value)),
        Err(keyring::Error::NoEntry) => Ok(None),
        Err(error) => Err(format!(
            "Unable to read Windows Credential Manager: {error}"
        )),
    }
}

fn write_secure_value(name: &str, value: &str) -> Result<(), String> {
    get_keyring_entry(name)?
        .set_password(value)
        .map_err(|error| format!("Unable to save data in Windows Credential Manager: {error}"))
}

fn clear_secure_value(name: &str) -> Result<(), String> {
    match get_keyring_entry(name)?.delete_credential() {
        Ok(()) | Err(keyring::Error::NoEntry) => Ok(()),
        Err(error) => Err(format!(
            "Unable to remove data from Windows Credential Manager: {error}"
        )),
    }
}

#[derive(Debug, Default, Serialize, Deserialize)]
struct LauncherConfig {
    microsoft_client_id: String,
}

fn launcher_config_path(app: &AppHandle) -> Result<PathBuf, String> {
    let dir = app
        .path()
        .app_config_dir()
        .map_err(|error| format!("Unable to locate Aqua's configuration directory: {error}"))?;
    Ok(dir.join("launcher.json"))
}

pub fn get_microsoft_client_id(app: &AppHandle) -> Result<String, String> {
    if let Some(client_id) = std::env::var("MICROSOFT_CLIENT_ID")
        .ok()
        .or_else(|| std::env::var("AQUA_MICROSOFT_CLIENT_ID").ok())
        .filter(|value| !value.trim().is_empty())
    {
        return validate_client_id(client_id.trim());
    }
    let file = launcher_config_path(app)?;
    match fs::read(&file) {
        Ok(contents) => {
            let config: LauncherConfig = serde_json::from_slice(&contents)
                .map_err(|error| format!("Unable to read Aqua launcher settings: {error}"))?;
            if config.microsoft_client_id.trim().is_empty() {
                Ok(String::new())
            } else {
                validate_client_id(config.microsoft_client_id.trim())
            }
        }
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(String::new()),
        Err(error) => Err(format!("Unable to read Aqua launcher settings: {error}")),
    }
}

fn validate_client_id(client_id: &str) -> Result<String, String> {
    if is_guid(client_id) {
        Ok(client_id.to_owned())
    } else {
        Err("Aqua's configured Microsoft application ID is invalid. The launcher sign-in app registration must provide a GUID client ID.".to_string())
    }
}

fn is_guid(value: &str) -> bool {
    value.len() == 36
        && value.bytes().enumerate().all(|(index, byte)| match index {
            8 | 13 | 18 | 23 => byte == b'-',
            _ => byte.is_ascii_hexdigit(),
        })
}

fn set_auth_status(status: AuthStatus) {
    if let Ok(mut current) = AUTH_STATUS.lock() {
        *current = status;
    }
}

pub fn get_auth_status() -> Result<AuthStatus, String> {
    AUTH_STATUS
        .lock()
        .map(|status| status.clone())
        .map_err(|_| "Microsoft sign-in status is unavailable.".to_string())
}

pub async fn get_account_state(client_id: &str) -> Result<AccountState, String> {
    let Some(profile_text) = read_secure_value("microsoft-profile")? else {
        return Ok(signed_out("Not signed in"));
    };
    let account: AccountState = serde_json::from_str(&profile_text)
        .map_err(|error| format!("Saved Microsoft account data is invalid: {error}"))?;
    let expiry = read_secure_value("microsoft-access-token-expiry")?
        .and_then(|value| value.parse::<i64>().ok());
    if expiry.is_some_and(|expiry| expiry > chrono::Utc::now().timestamp() + 90) {
        return Ok(account);
    }

    let Some(refresh_token) = read_secure_value("microsoft-refresh-token")? else {
        clear_account_credentials()?;
        return Ok(signed_out("Your Microsoft session expired. Sign in again."));
    };
    if client_id.trim().is_empty() {
        return Ok(signed_out(
            "Your Microsoft session needs renewal. Configure the application ID and sign in again.",
        ));
    }

    let refresh = reqwest::Client::builder()
        .timeout(Duration::from_secs(30))
        .build()
        .map_err(|error| format!("Unable to prepare Microsoft session refresh: {error}"))?
        .post("https://login.microsoftonline.com/consumers/oauth2/v2.0/token")
        .form(&[
            ("client_id", client_id),
            ("refresh_token", refresh_token.as_str()),
            ("grant_type", "refresh_token"),
            ("scope", MICROSOFT_SCOPE),
        ])
        .send()
        .await
        .map_err(|error| format!("Unable to refresh your Microsoft session: {error}"))?;
    if !refresh.status().is_success() {
        let status = refresh.status();
        let body = refresh
            .text()
            .await
            .unwrap_or_else(|_| "unknown Microsoft token error".to_string());
        if status.is_client_error() {
            clear_account_credentials()?;
            return Ok(signed_out(format!(
                "Your Microsoft session expired. Sign in again. ({})",
                body.lines()
                    .next()
                    .unwrap_or("Microsoft rejected the refresh token")
            )));
        }
        return Err(format!(
            "Microsoft could not refresh your session (HTTP {status}): {body}"
        ));
    }

    let token: TokenResponse = refresh
        .json()
        .await
        .map_err(|error| format!("Microsoft returned an invalid refresh response: {error}"))?;
    let profile = fetch_graph_profile(&token.access_token).await?;
    let refreshed_account = AccountState {
        signed_in: true,
        display_name: profile.display_name,
        email: profile.email,
        gamertag: None,
        profile_image: None,
        sign_in_status: "Signed in".to_string(),
    };
    store_account_credentials(&token, &refreshed_account, false)?;
    Ok(refreshed_account)
}

fn signed_out(status: impl Into<String>) -> AccountState {
    AccountState {
        signed_in: false,
        display_name: String::new(),
        email: None,
        gamertag: None,
        profile_image: None,
        sign_in_status: status.into(),
    }
}

fn clear_account_credentials() -> Result<(), String> {
    for key in [
        "microsoft-profile",
        "microsoft-access-token",
        "microsoft-access-token-expiry",
        "microsoft-refresh-token",
    ] {
        clear_secure_value(key)?;
    }
    Ok(())
}

pub fn start_microsoft_auth(app: &AppHandle) -> AuthStartResult {
    if AUTH_STATUS
        .lock()
        .map(|status| status.pending)
        .unwrap_or(false)
    {
        return AuthStartResult {
            started: false,
            error: Some("Microsoft sign-in is already in progress.".to_string()),
        };
    }
    let client_id = match get_microsoft_client_id(app) {
        Ok(client_id) if !client_id.is_empty() => client_id,
        Ok(_) => {
            let error = "Microsoft sign-in is not configured in this Aqua build. A publisher-managed public-client app registration is required for personal Microsoft accounts, authorization code with PKCE, and redirect URI http://localhost:8765/callback.".to_string();
            set_auth_status(AuthStatus {
                pending: false,
                error: Some(error.clone()),
            });
            return AuthStartResult {
                started: false,
                error: Some(error),
            };
        }
        Err(error) => {
            return AuthStartResult {
                started: false,
                error: Some(error),
            };
        }
    };

    let listener = match TcpListener::bind("localhost:8765") {
        Ok(listener) => listener,
        Err(error) => {
            return AuthStartResult {
                started: false,
                error: Some(format!(
                    "Aqua could not open the Microsoft sign-in callback at localhost:8765: {error}"
                )),
            };
        }
    };
    if let Err(error) = listener.set_nonblocking(true) {
        return AuthStartResult {
            started: false,
            error: Some(format!(
                "Unable to prepare the Microsoft callback listener: {error}"
            )),
        };
    }

    let verifier = generate_pkce_verifier();
    let challenge = base64_url_encode(&Sha256::digest(verifier.as_bytes()));
    let state = generate_nonce();
    let authorization_url = format!(
        "https://login.microsoftonline.com/consumers/oauth2/v2.0/authorize?client_id={}&response_type=code&redirect_uri={}&response_mode=query&scope={}&state={}&code_challenge={}&code_challenge_method=S256",
        urlencoding::encode(&client_id),
        urlencoding::encode(MICROSOFT_REDIRECT_URI),
        urlencoding::encode(MICROSOFT_SCOPE),
        urlencoding::encode(&state),
        urlencoding::encode(&challenge),
    );
    set_auth_status(AuthStatus {
        pending: true,
        error: None,
    });

    let callback_state = state.clone();
    thread::spawn(move || {
        let deadline = Instant::now() + Duration::from_secs(180);
        let (mut stream, _) = loop {
            match listener.accept() {
                Ok(connection) => break connection,
                Err(error) if error.kind() == std::io::ErrorKind::WouldBlock => {
                    if Instant::now() >= deadline {
                        set_auth_status(AuthStatus {
                            pending: false,
                            error: Some(
                                "Microsoft sign-in timed out. Please try again.".to_string(),
                            ),
                        });
                        return;
                    }
                    thread::sleep(Duration::from_millis(100));
                }
                Err(error) => {
                    set_auth_status(AuthStatus {
                        pending: false,
                        error: Some(format!("Microsoft callback failed: {error}")),
                    });
                    return;
                }
            }
        };
        if let Err(error) = stream.set_read_timeout(Some(Duration::from_secs(5))) {
            set_auth_status(AuthStatus {
                pending: false,
                error: Some(format!(
                    "Unable to prepare the Microsoft callback socket: {error}"
                )),
            });
            return;
        }

        let mut request = [0u8; 8192];
        let bytes_read = match stream.read(&mut request) {
            Ok(bytes) => bytes,
            Err(error) => {
                set_auth_status(AuthStatus {
                    pending: false,
                    error: Some(format!("Unable to read Microsoft's callback: {error}")),
                });
                return;
            }
        };
        let request_text = String::from_utf8_lossy(&request[..bytes_read]);
        let request_target = request_text
            .lines()
            .next()
            .and_then(|line| line.split_whitespace().nth(1))
            .unwrap_or("");
        let callback = match parse_microsoft_callback(request_target) {
            Ok(callback) => callback,
            Err(error) => {
                write_callback_response(&mut stream, "400 Bad Request", &error);
                set_auth_status(AuthStatus {
                    pending: false,
                    error: Some(error),
                });
                return;
            }
        };

        if callback.state.as_deref() != Some(callback_state.as_str()) {
            write_callback_response(
                &mut stream,
                "400 Bad Request",
                "Sign-in state validation failed.",
            );
            set_auth_status(AuthStatus {
                pending: false,
                error: Some("Microsoft sign-in state validation failed. Try again.".to_string()),
            });
            return;
        }
        if let Some(error) = callback.error {
            let detail = callback.error_description.unwrap_or(error);
            write_callback_response(
                &mut stream,
                "400 Bad Request",
                "Microsoft sign-in was cancelled or rejected.",
            );
            set_auth_status(AuthStatus {
                pending: false,
                error: Some(format_microsoft_auth_error(&detail)),
            });
            return;
        }
        let Some(code) = callback.code else {
            write_callback_response(
                &mut stream,
                "400 Bad Request",
                "Microsoft did not return an authorization code.",
            );
            set_auth_status(AuthStatus {
                pending: false,
                error: Some(
                    "Microsoft did not return an authorization code. Try signing in again."
                        .to_string(),
                ),
            });
            return;
        };

        match exchange_blocking(&client_id, &code, &verifier) {
            Ok(()) => {
                write_callback_response(
                    &mut stream,
                    "200 OK",
                    "Microsoft sign-in complete. You can close this window and return to Aqua.",
                );
                set_auth_status(AuthStatus {
                    pending: false,
                    error: None,
                });
            }
            Err(error) => {
                write_callback_response(
                    &mut stream,
                    "400 Bad Request",
                    "Sign-in failed. Return to Aqua for details.",
                );
                set_auth_status(AuthStatus {
                    pending: false,
                    error: Some(error),
                });
            }
        }
    });

    #[cfg(target_os = "windows")]
    {
        use windows::core::HSTRING;
        use windows::Win32::UI::Shell::ShellExecuteW;
        use windows::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;

        let result = unsafe {
            ShellExecuteW(
                None,
                &HSTRING::from("open"),
                &HSTRING::from(&authorization_url),
                None,
                None,
                SW_SHOWNORMAL,
            )
        };
        let code = result.0 as usize;
        if code <= 32 {
            let error = format!(
                "Windows could not open the Microsoft sign-in page (activation error {code})."
            );
            set_auth_status(AuthStatus {
                pending: false,
                error: Some(error.clone()),
            });
            return AuthStartResult {
                started: false,
                error: Some(error),
            };
        }
    }

    #[cfg(not(target_os = "windows"))]
    {
        set_auth_status(AuthStatus {
            pending: false,
            error: Some("Microsoft sign-in is only supported on Windows.".to_string()),
        });
        return AuthStartResult {
            started: false,
            error: Some("Microsoft sign-in is only supported on Windows.".to_string()),
        };
    }

    AuthStartResult {
        started: true,
        error: None,
    }
}

fn write_callback_response(stream: &mut std::net::TcpStream, status: &str, message: &str) {
    let message = message
        .replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('"', "&quot;")
        .replace('\'', "&#39;");
    let body = format!(
        "<!doctype html><html><body style=\"font:16px Segoe UI,sans-serif;background:#141417;color:#eceef2;padding:48px\"><h2>Aqua Bedrock</h2><p>{message}</p></body></html>"
    );
    let response = format!(
        "HTTP/1.1 {status}\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
        body.len()
    );
    let _ = stream.write_all(response.as_bytes());
    let _ = stream.shutdown(std::net::Shutdown::Both);
}

#[derive(Debug, Default, PartialEq, Eq)]
struct MicrosoftCallback {
    code: Option<String>,
    state: Option<String>,
    error: Option<String>,
    error_description: Option<String>,
}

fn parse_microsoft_callback(request_target: &str) -> Result<MicrosoftCallback, String> {
    let (path, query) = request_target
        .split_once('?')
        .unwrap_or((request_target, ""));
    if path != "/callback" {
        return Err("Microsoft returned an unexpected callback URL.".to_string());
    }

    let mut callback = MicrosoftCallback::default();
    for field in query.split('&').filter(|field| !field.is_empty()) {
        let mut parts = field.splitn(2, '=');
        let key = urlencoding::decode(parts.next().unwrap_or(""))
            .map_err(|error| format!("Microsoft returned an invalid callback: {error}"))?
            .into_owned();
        let value = parts.next().unwrap_or("").replace('+', " ");
        let value = urlencoding::decode(&value)
            .map_err(|error| format!("Microsoft returned an invalid callback: {error}"))?
            .into_owned();

        let slot = match key.as_str() {
            "code" => &mut callback.code,
            "state" => &mut callback.state,
            "error" => &mut callback.error,
            "error_description" => &mut callback.error_description,
            _ => continue,
        };
        if slot.replace(value).is_some() {
            return Err(format!("Microsoft returned a duplicate {key} value."));
        }
    }
    Ok(callback)
}

fn exchange_blocking(client_id: &str, code: &str, verifier: &str) -> Result<(), String> {
    let client = reqwest::blocking::Client::builder()
        .timeout(Duration::from_secs(30))
        .build()
        .map_err(|error| format!("Unable to prepare Microsoft sign-in: {error}"))?;
    let response = client
        .post("https://login.microsoftonline.com/consumers/oauth2/v2.0/token")
        .form(&[
            ("client_id", client_id),
            ("code", code),
            ("redirect_uri", MICROSOFT_REDIRECT_URI),
            ("grant_type", "authorization_code"),
            ("code_verifier", verifier),
            ("scope", MICROSOFT_SCOPE),
        ])
        .send()
        .map_err(|error| format!("Unable to contact Microsoft: {error}"))?;
    if !response.status().is_success() {
        let body = response
            .text()
            .unwrap_or_else(|_| "unknown Microsoft OAuth error".to_string());
        let detail = serde_json::from_str::<OAuthErrorResponse>(&body)
            .ok()
            .and_then(|error| error.error_description.or(error.error))
            .unwrap_or(body);
        return Err(format_microsoft_auth_error(&detail));
    }
    let token: TokenResponse = response
        .json()
        .map_err(|error| format!("Microsoft returned an invalid token response: {error}"))?;
    let account = fetch_graph_profile_blocking(&token.access_token)?;
    store_account_credentials(&token, &account, true)
}

fn format_microsoft_auth_error(detail: &str) -> String {
    let normalized = detail.to_ascii_lowercase();
    if normalized.contains("aadsts700016") {
        return "Microsoft could not find Aqua's app registration (AADSTS700016). The launcher build is missing a valid public-client application ID; contact the Aqua publisher.".to_string();
    }
    if normalized.contains("aadsts50011") {
        return "Microsoft rejected the sign-in redirect (AADSTS50011). The app registration must include http://localhost:8765/callback exactly.".to_string();
    }
    if normalized.contains("aadsts7000218") || normalized.contains("unauthorized_client") {
        return "Microsoft rejected this app as a public client. The app registration must support authorization code with PKCE and must not require a client secret.".to_string();
    }
    format!("Microsoft sign-in was rejected: {detail}")
}

fn fetch_graph_profile_blocking(access_token: &str) -> Result<AccountState, String> {
    let client = reqwest::blocking::Client::builder()
        .timeout(Duration::from_secs(30))
        .build()
        .map_err(|error| format!("Unable to prepare Microsoft profile lookup: {error}"))?;
    let response = client
        .get("https://graph.microsoft.com/v1.0/me")
        .bearer_auth(access_token)
        .header("Accept", "application/json")
        .send()
        .map_err(|error| format!("Unable to fetch your Microsoft profile: {error}"))?;
    if !response.status().is_success() {
        let body = response
            .text()
            .unwrap_or_else(|_| "unable to read Microsoft profile response".to_string());
        return Err(format!("Microsoft profile lookup failed: {body}"));
    }
    let user: MicrosoftUser = response
        .json()
        .map_err(|error| format!("Microsoft returned invalid profile data: {error}"))?;
    let principal = user.user_principal_name.clone();
    Ok(AccountState {
        signed_in: true,
        display_name: user
            .display_name
            .or_else(|| principal.clone())
            .unwrap_or_else(|| "Microsoft account".to_string()),
        email: user.mail.or(principal),
        gamertag: None,
        profile_image: None,
        sign_in_status: "Signed in".to_string(),
    })
}

fn store_account_credentials(
    token: &TokenResponse,
    account: &AccountState,
    clear_missing_refresh_token: bool,
) -> Result<(), String> {
    let lifetime = token
        .expires_in
        .and_then(|seconds| i64::try_from(seconds).ok())
        .unwrap_or(3600);
    let expires_at = chrono::Utc::now().timestamp().saturating_add(lifetime);
    let serialized = serde_json::to_string(account)
        .map_err(|error| format!("Unable to serialize the Microsoft profile: {error}"))?;
    let result = (|| {
        write_secure_value("microsoft-access-token", &token.access_token)?;
        write_secure_value("microsoft-access-token-expiry", &expires_at.to_string())?;
        if let Some(refresh_token) = &token.refresh_token {
            write_secure_value("microsoft-refresh-token", refresh_token)?;
        } else if clear_missing_refresh_token {
            clear_secure_value("microsoft-refresh-token")?;
        }
        write_secure_value("microsoft-profile", &serialized)
    })();
    if result.is_err() {
        let _ = clear_account_credentials();
    }
    result
}

pub fn sign_out_microsoft() -> Result<bool, String> {
    clear_account_credentials()?;
    Ok(true)
}

#[derive(Debug, Serialize, Deserialize)]
struct GraphProfile {
    display_name: String,
    email: Option<String>,
}

async fn fetch_graph_profile(access_token: &str) -> Result<GraphProfile, String> {
    let client = reqwest::Client::builder()
        .timeout(Duration::from_secs(30))
        .build()
        .map_err(|error| format!("Unable to prepare Microsoft profile lookup: {error}"))?;
    let response = client
        .get("https://graph.microsoft.com/v1.0/me")
        .bearer_auth(access_token)
        .header("Accept", "application/json")
        .send()
        .await
        .map_err(|err| format!("Unable to fetch account profile: {err}"))?;

    if !response.status().is_success() {
        let body = response
            .text()
            .await
            .unwrap_or_else(|_| "unable to read Microsoft profile response".to_string());
        return Err(format!("Microsoft profile lookup failed: {body}"));
    }

    let user: MicrosoftUser = response
        .json()
        .await
        .map_err(|err| format!("Invalid Microsoft profile data: {err}"))?;

    let principal = user.user_principal_name.clone();
    Ok(GraphProfile {
        display_name: user
            .display_name
            .or_else(|| principal.clone())
            .unwrap_or_else(|| "Microsoft account".to_string()),
        email: user.mail.or(principal),
    })
}

fn generate_pkce_verifier() -> String {
    let mut bytes = [0u8; 64];
    let mut rng = StdRng::from_os_rng();
    rng.fill_bytes(&mut bytes);
    base64_url_encode(&bytes)
}

fn generate_nonce() -> String {
    let mut bytes = [0u8; 16];
    let mut rng = StdRng::from_os_rng();
    rng.fill_bytes(&mut bytes);
    base64_url_encode(&bytes)
}

fn base64_url_encode(bytes: &[u8]) -> String {
    URL_SAFE_NO_PAD.encode(bytes)
}

#[cfg(test)]
mod auth_tests {
    use super::{
        format_microsoft_auth_error, is_guid, parse_game_window_handle, parse_microsoft_callback,
        parse_tasklist_pid, LaunchMode, MicrosoftCallback,
    };

    #[test]
    fn parses_encoded_microsoft_callback_fields() {
        let callback = parse_microsoft_callback(
            "/callback?code=auth%2Bcode&state=state%2Bvalue&scope=profile",
        )
        .expect("valid callback");

        assert_eq!(
            callback,
            MicrosoftCallback {
                code: Some("auth+code".to_string()),
                state: Some("state+value".to_string()),
                error: None,
                error_description: None,
            }
        );
    }

    #[test]
    fn rejects_callback_path_and_duplicate_state() {
        assert!(parse_microsoft_callback("/other?code=auth&state=state").is_err());
        assert!(parse_microsoft_callback("/callback?code=auth&state=first&state=second").is_err());
    }

    #[test]
    fn validates_application_client_id_as_guid() {
        assert!(is_guid("a1b2c3d4-e5f6-47a8-9012-abcdefabcdef"));
        assert!(!is_guid("not-a-guid"));
        assert!(!is_guid("a1b2c3d4-e5f6-47a8-9012-abcdefabcdeg"));
    }

    #[test]
    fn explains_common_microsoft_app_registration_failures() {
        assert!(format_microsoft_auth_error(
            "AADSTS700016: Application with identifier was not found."
        )
        .contains("missing a valid public-client application ID"));
        assert!(format_microsoft_auth_error(
            "AADSTS50011: The redirect URI specified in the request does not match."
        )
        .contains("http://localhost:8765/callback exactly"));
    }

    #[test]
    fn launch_mode_names_match_the_frontend_protocol() {
        assert_eq!(
            serde_json::from_str::<LaunchMode>("\"aqua\"").expect("Aqua mode"),
            LaunchMode::Aqua
        );
        assert_eq!(
            serde_json::from_str::<LaunchMode>("\"vanilla\"").expect("Vanilla mode"),
            LaunchMode::Vanilla
        );
    }

    #[test]
    fn tasklist_process_fallback_handles_running_and_idle_states() {
        assert_eq!(
            parse_tasklist_pid(
                "\"Minecraft.Windows.exe\",\"4321\",\"Console\",\"1\",\"1,234 K\"\r\n"
            )
            .expect("valid tasklist row"),
            Some(4321)
        );
        assert_eq!(
            parse_tasklist_pid("INFO: No tasks are running which match the specified criteria.\n")
                .expect("idle tasklist output"),
            None
        );
    }

    #[test]
    fn game_window_handle_parser_handles_missing_and_invalid_values() {
        assert_eq!(parse_game_window_handle("").expect("empty handle"), None);
        assert_eq!(parse_game_window_handle("0").expect("zero handle"), None);
        assert_eq!(
            parse_game_window_handle("4524090").expect("valid window handle"),
            Some(4_524_090)
        );
        assert!(parse_game_window_handle("invalid").is_err());
    }

    #[cfg(target_os = "windows")]
    #[test]
    fn game_status_is_a_valid_running_or_idle_state() {
        let status = super::get_game_status().expect("Windows process state should be queryable");
        assert_eq!(status.running, status.pid.is_some());
    }
}
