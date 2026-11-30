pub mod emotes;
mod game;
mod installations;
mod overlay;
use tauri::Manager;

#[tauri::command]
fn detect_installations() -> installations::DiscoveryResult {
    installations::discover()
}

#[tauri::command]
fn get_saved_installations(
    app: tauri::AppHandle,
) -> Result<Vec<installations::Installation>, String> {
    installations::saved(&app)
}

#[tauri::command]
fn select_and_add_installation(
    app: tauri::AppHandle,
) -> Result<Option<installations::Installation>, String> {
    installations::select_and_add(&app)
}

#[tauri::command]
fn remove_saved_installation(
    app: tauri::AppHandle,
    id: String,
) -> Result<Vec<installations::Installation>, String> {
    installations::remove_saved(&app, &id)
}

#[tauri::command]
fn check_saved_installation(
    app: tauri::AppHandle,
    id: String,
) -> Result<installations::Installation, String> {
    installations::check_saved(&app, &id)
}

#[tauri::command]
async fn launch_game(
    mode: game::LaunchMode,
    path: Option<String>,
) -> Result<game::LaunchResult, String> {
    tauri::async_runtime::spawn_blocking(move || game::launch_game(mode, path.as_deref()))
        .await
        .map_err(|error| format!("Minecraft launch task failed: {error}"))
}

#[tauri::command]
async fn get_game_status() -> Result<game::GameStatus, String> {
    tauri::async_runtime::spawn_blocking(game::get_game_status)
        .await
        .map_err(|error| format!("Minecraft status check failed: {error}"))?
}

#[tauri::command]
async fn start_aqua_overlay(
    app: tauri::AppHandle,
    manager: tauri::State<'_, overlay::OverlayManager>,
    game_pid: u32,
    install_path: String,
) -> Result<overlay::OverlayStartResult, String> {
    let manager = manager.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let process_identity = installations::validated_gdk_process_identity(Some(&install_path))?;
        let game_window_handle = game::game_window_handle(game_pid)?;
        manager.start(&app, game_pid, game_window_handle, &process_identity)
    })
    .await
    .map_err(|error| format!("Aqua overlay startup task failed: {error}"))?
}

#[tauri::command]
async fn stop_aqua_overlay(
    manager: tauri::State<'_, overlay::OverlayManager>,
) -> Result<(), String> {
    let manager = manager.inner().clone();
    tauri::async_runtime::spawn_blocking(move || manager.stop())
        .await
        .map_err(|error| format!("Aqua overlay stop task failed: {error}"))?
}

#[tauri::command]
fn get_aqua_overlay_status(
    manager: tauri::State<'_, overlay::OverlayManager>,
) -> Result<overlay::OverlayStatus, String> {
    manager.status()
}

#[tauri::command]
async fn get_account_state(app: tauri::AppHandle) -> Result<game::AccountState, String> {
    let client_id = game::get_microsoft_client_id(&app)?;
    game::get_account_state(&client_id).await
}

#[tauri::command]
fn get_auth_status() -> Result<game::AuthStatus, String> {
    game::get_auth_status()
}

#[tauri::command]
fn start_microsoft_auth(app: tauri::AppHandle) -> game::AuthStartResult {
    game::start_microsoft_auth(&app)
}

#[tauri::command]
fn sign_out_microsoft() -> Result<bool, String> {
    game::sign_out_microsoft()
}

#[tauri::command]
fn scan_packs() -> game::PackScanResult {
    game::scan_packs()
}

#[tauri::command]
fn open_pack_folder(folder: String) -> Result<String, String> {
    game::open_pack_folder(folder)
}

#[tauri::command]
fn import_pack(file_path: String, backup_existing: bool) -> Result<game::PackImportResult, String> {
    game::import_pack(file_path, backup_existing)
}

#[tauri::command]
fn set_pack_enabled(
    pack_path: String,
    enabled: bool,
    world_path: Option<String>,
) -> Result<(), String> {
    game::set_pack_enabled(pack_path, enabled, world_path)
}

#[tauri::command]
fn remove_pack(pack_path: String) -> Result<(), String> {
    game::remove_pack(pack_path)
}

#[tauri::command]
fn build_emote_pack(app: tauri::AppHandle) -> Result<emotes::ConversionReport, String> {
    emotes::build_and_install(&emote_source(&app)?, &emote_data_directory()?)
}

#[tauri::command]
fn ensure_emote_pack(app: tauri::AppHandle) -> Result<Option<emotes::ConversionReport>, String> {
    let data_directory = emote_data_directory()?;
    let emote_directory = data_directory.join("emotes");
    let catalog_path = emote_directory.join("wheel-catalog.tsv");
    let catalog_ready = std::fs::read_to_string(&catalog_path)
        .map(|catalog| catalog.lines().any(|line| line.starts_with("E\t")))
        .unwrap_or(false);
    let pack_installed = game::scan_packs().packs.iter().any(|pack| {
        pack.name.eq_ignore_ascii_case("Aqua Emotes")
            && pack.pack_type.eq_ignore_ascii_case("resource")
    });
    if catalog_ready && pack_installed {
        return Ok(None);
    }
    emotes::build_and_install(&emote_source(&app)?, &data_directory).map(Some)
}

fn emote_source(app: &tauri::AppHandle) -> Result<std::path::PathBuf, String> {
    let packaged_source = app
        .path()
        .resource_dir()
        .map_err(|error| format!("Unable to locate packaged emote sources: {error}"))?
        .join("Media")
        .join("Emotes");
    let development_source = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("..")
        .join("Media")
        .join("Emotes");
    Ok(if packaged_source.is_dir() {
        packaged_source
    } else {
        development_source
    })
}

fn emote_data_directory() -> Result<std::path::PathBuf, String> {
    Ok(dirs::data_local_dir()
        .ok_or_else(|| "Unable to locate the local application data directory.".to_string())?
        .join("AquaBedrock"))
}

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    tauri::Builder::default()
        .manage(overlay::OverlayManager::default())
        .plugin(tauri_plugin_dialog::init())
        .invoke_handler(tauri::generate_handler![
            detect_installations,
            get_saved_installations,
            select_and_add_installation,
            remove_saved_installation,
            check_saved_installation,
            launch_game,
            get_game_status,
            start_aqua_overlay,
            stop_aqua_overlay,
            get_aqua_overlay_status,
            get_account_state,
            get_auth_status,
            start_microsoft_auth,
            sign_out_microsoft,
            scan_packs,
            open_pack_folder,
            import_pack,
            set_pack_enabled,
            remove_pack,
            build_emote_pack,
            ensure_emote_pack
        ])
        .run(tauri::generate_context!())
        .expect("error while running Aqua Bedrock");
}
