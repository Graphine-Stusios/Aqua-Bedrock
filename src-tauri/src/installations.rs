use serde::{Deserialize, Serialize};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use tauri::{AppHandle, Manager};
use tauri_plugin_dialog::DialogExt;

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub enum InstallationStatus {
    NotFound,
    DirectoryFound,
    Recognized,
    ValidatedLaunchable,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Installation {
    pub id: String,
    pub kind: String,
    pub runtime: String,
    pub display_name: String,
    pub version: Option<String>,
    pub package_version: Option<String>,
    pub package_name: Option<String>,
    pub path: String,
    pub source: String,
    pub status: InstallationStatus,
    pub launchable: bool,
    pub executable_path: Option<String>,
    pub package_identity: Option<String>,
    pub application_id: Option<String>,
    pub title_id: Option<String>,
    pub message: Option<String>,
}

#[derive(Debug, Serialize)]
pub struct DiscoveryResult {
    pub status: InstallationStatus,
    pub installations: Vec<Installation>,
    pub scanned_at: String,
    pub notes: Vec<String>,
}

#[derive(Debug, Serialize, Deserialize)]
struct StoredInstallation {
    path: String,
}

#[derive(Debug, Deserialize, Clone)]
#[serde(rename_all = "PascalCase")]
struct RegisteredPackage {
    name: String,
    install_location: String,
    package_family_name: String,
    version: String,
    publisher: String,
    signature_kind: String,
    #[serde(default, deserialize_with = "deserialize_string_list")]
    application_ids: Vec<String>,
}

#[derive(Debug)]
pub struct WindowsActivationTarget {
    pub package_family_name: String,
    pub application_id: String,
    pub install_location: String,
    pub is_gdk: bool,
    pub executable_path: Option<String>,
    pub package_name: String,
    pub package_version: String,
}

#[derive(Debug, Clone)]
pub struct GdkProcessIdentity {
    pub executable_path: String,
    pub package_family_name: String,
    pub package_name: String,
    pub package_version: String,
}

fn deserialize_string_list<'de, D>(deserializer: D) -> Result<Vec<String>, D::Error>
where
    D: serde::Deserializer<'de>,
{
    let value = serde_json::Value::deserialize(deserializer)?;
    Ok(match value {
        serde_json::Value::String(value) => vec![value],
        serde_json::Value::Array(values) => values
            .into_iter()
            .filter_map(|value| value.as_str().map(str::to_owned))
            .collect(),
        _ => Vec::new(),
    })
}

fn installation_id(path: &Path) -> String {
    path.to_string_lossy().to_ascii_lowercase()
}

fn state_file(app: &AppHandle) -> Result<PathBuf, String> {
    let data_dir = app
        .path()
        .app_data_dir()
        .map_err(|error| format!("Unable to locate Aqua's application data directory: {error}"))?;
    Ok(data_dir.join("minecraft-installations.json"))
}

fn read_saved_paths_at(file: &Path) -> Result<Vec<StoredInstallation>, String> {
    match fs::read(&file) {
        Ok(contents) => serde_json::from_slice(&contents)
            .map_err(|error| format!("Unable to read saved Minecraft installations: {error}")),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(Vec::new()),
        Err(error) => Err(format!(
            "Unable to read saved Minecraft installations: {error}"
        )),
    }
}

fn read_saved_paths(app: &AppHandle) -> Result<Vec<StoredInstallation>, String> {
    read_saved_paths_at(&state_file(app)?)
}

fn write_saved_paths_at(file: &Path, installations: &[StoredInstallation]) -> Result<(), String> {
    let parent = file
        .parent()
        .ok_or_else(|| "Aqua's application data directory is unavailable.".to_string())?;
    fs::create_dir_all(parent)
        .map_err(|error| format!("Unable to create Aqua's application data directory: {error}"))?;
    let contents = serde_json::to_vec_pretty(installations)
        .map_err(|error| format!("Unable to serialize saved installations: {error}"))?;
    fs::write(file, contents)
        .map_err(|error| format!("Unable to save Minecraft installations: {error}"))
}

fn write_saved_paths(app: &AppHandle, installations: &[StoredInstallation]) -> Result<(), String> {
    write_saved_paths_at(&state_file(app)?, installations)
}

fn find_package<'a>(
    path: &Path,
    packages: &'a [RegisteredPackage],
) -> Option<&'a RegisteredPackage> {
    let normalized = installation_id(path);
    packages
        .iter()
        .find(|package| installation_id(Path::new(&package.install_location)) == normalized)
}

fn registered_packages() -> Result<Vec<RegisteredPackage>, String> {
    #[cfg(target_os = "windows")]
    {
        let script = "$ErrorActionPreference='Stop'; $packages=@(Get-AppxPackage -Name 'Microsoft.MinecraftUWP' -ErrorAction SilentlyContinue; Get-AppxPackage -Name 'Microsoft.MinecraftWindowsBeta' -ErrorAction SilentlyContinue); $result=foreach($package in $packages){$manifest=Get-AppxPackageManifest -Package $package; [pscustomobject]@{Name=$package.Name;InstallLocation=$package.InstallLocation;PackageFamilyName=$package.PackageFamilyName;Version=$package.Version.ToString();Publisher=$package.Publisher;SignatureKind=$package.SignatureKind.ToString();ApplicationIds=@($manifest.Package.Applications.Application | ForEach-Object {$_.Id})}}; ConvertTo-Json -InputObject @($result) -Compress";
        let output = Command::new("powershell.exe")
            .args(["-NoProfile", "-NonInteractive", "-Command", script])
            .output()
            .map_err(|error| {
                format!("Unable to query Windows Minecraft package registrations: {error}")
            })?;
        if !output.status.success() {
            return Err(format!(
                "Windows package query failed: {}",
                String::from_utf8_lossy(&output.stderr).trim()
            ));
        }
        let output = String::from_utf8(output.stdout)
            .map_err(|error| format!("Windows package query returned invalid text: {error}"))?;
        let output = output.trim();
        if output.is_empty() {
            return Ok(Vec::new());
        }
        let packages: Vec<RegisteredPackage> = serde_json::from_str(output)
            .map_err(|error| format!("Unable to parse Windows package information: {error}"))?;
        Ok(packages
            .into_iter()
            .filter(|package| {
                matches!(
                    package.name.as_str(),
                    "Microsoft.MinecraftUWP" | "Microsoft.MinecraftWindowsBeta"
                )
            })
            .collect())
    }

    #[cfg(not(target_os = "windows"))]
    {
        Ok(Vec::new())
    }
}

pub fn windows_activation_target(
    selected_path: Option<&str>,
) -> Result<WindowsActivationTarget, String> {
    if let Some(selected_path) = selected_path {
        if !Path::new(selected_path).exists() {
            return Err(format!(
                "Minecraft installation not found at the selected location: {selected_path}"
            ));
        }
    }

    let packages = registered_packages()?;
    let roots = mounted_drive_roots()?;
    let gdk_installations = scan_xbox_games_roots(&roots, &packages);

    let selected_gdk = selected_path.and_then(|selected_path| {
        let selected_id = installation_id(Path::new(selected_path));
        gdk_installations
            .iter()
            .find(|installation| installation.id == selected_id)
    });
    let selected_gdk = if let Some(installation) = selected_gdk {
        Some(installation)
    } else if let Some(selected_path) = selected_path {
        let selected_package = find_package(Path::new(selected_path), &packages);
        selected_package.and_then(|package| {
            gdk_installations.iter().find(|installation| {
                installation.kind == "gdk"
                    && installation.package_name.as_deref() == Some(&package.name)
                    && installation.package_version.as_deref() == Some(&package.version)
            })
        })
    } else {
        gdk_installations
            .iter()
            .find(|installation| installation.launchable)
    };

    if let Some(installation) = selected_gdk {
        if !installation.launchable
            || installation.status != InstallationStatus::ValidatedLaunchable
        {
            return Err(installation.message.clone().unwrap_or_else(|| {
                "The GDK installation is present but Windows has not validated it for launch."
                    .to_string()
            }));
        }
        let package = packages
            .iter()
            .find(|package| {
                Some(package.package_family_name.as_str())
                    == installation.package_identity.as_deref()
            })
            .ok_or_else(|| {
                "Windows no longer reports the validated GDK package registration.".to_string()
            })?;
        let application_id = installation.application_id.clone().ok_or_else(|| {
            "The GDK package manifest does not declare a Windows activation entry.".to_string()
        })?;
        return Ok(WindowsActivationTarget {
            package_family_name: package.package_family_name.clone(),
            application_id,
            install_location: installation.path.clone(),
            is_gdk: true,
            executable_path: installation.executable_path.clone(),
            package_name: package.name.clone(),
            package_version: package.version.clone(),
        });
    }

    let selected_package = if let Some(selected_path) = selected_path {
        let selected_path = Path::new(selected_path);
        let package = find_package(selected_path, &packages).ok_or_else(|| {
            "The selected folder is not a validated GDK installation or registered legacy Minecraft package. Rescan installations and select the installed game.".to_string()
        })?;
        if package_has_gdk_metadata(package) {
            return Err(
                "Windows has a GDK package registration, but matching XboxGames content was not validated."
                    .to_string(),
            );
        }
        package
    } else {
        packages
            .iter()
            .find(|package| {
                !package_has_gdk_metadata(package)
                    && package.name == "Microsoft.MinecraftWindowsBeta"
            })
            .or_else(|| {
                packages
                    .iter()
                    .find(|package| !package_has_gdk_metadata(package))
            })
            .ok_or_else(|| {
                "Minecraft installation not found: no validated GDK installation or supported legacy package is registered."
                    .to_string()
            })?
    };

    let installation = inspect_path(
        Path::new(&selected_package.install_location),
        "Legacy Windows package registration",
        Some(selected_package),
    );
    if !installation.launchable || installation.status != InstallationStatus::ValidatedLaunchable {
        return Err(installation.message.unwrap_or_else(|| {
            "Windows could not validate the registered legacy Minecraft package.".to_string()
        }));
    }
    let application_id = selected_package
        .application_ids
        .iter()
        .find(|id| !id.trim().is_empty())
        .cloned()
        .ok_or_else(|| "Windows did not report an application entry for Minecraft.".to_string())?;
    Ok(WindowsActivationTarget {
        package_family_name: selected_package.package_family_name.clone(),
        application_id,
        install_location: selected_package.install_location.clone(),
        is_gdk: false,
        executable_path: installation.executable_path.clone(),
        package_name: selected_package.name.clone(),
        package_version: selected_package.version.clone(),
    })
}

pub fn validated_gdk_process_identity(
    selected_path: Option<&str>,
) -> Result<GdkProcessIdentity, String> {
    let target = windows_activation_target(selected_path)?;
    if !target.is_gdk {
        return Err(
            "The Aqua companion overlay requires a validated modern GDK installation.".to_string(),
        );
    }
    let executable_path = target
        .executable_path
        .ok_or_else(|| "The validated GDK installation has no executable path.".to_string())?;
    Ok(GdkProcessIdentity {
        executable_path,
        package_family_name: target.package_family_name,
        package_name: target.package_name,
        package_version: target.package_version,
    })
}

fn package_has_gdk_metadata(package: &RegisteredPackage) -> bool {
    let path = Path::new(&package.install_location);
    path.join("MicrosoftGame.Config").is_file()
        || path.join("Content").join("MicrosoftGame.Config").is_file()
}

#[cfg(target_os = "windows")]
fn mounted_drive_roots() -> Result<Vec<PathBuf>, String> {
    use windows::core::PCWSTR;
    use windows::Win32::Storage::FileSystem::{GetDriveTypeW, GetLogicalDrives};

    let drive_mask = unsafe { GetLogicalDrives() };
    if drive_mask == 0 {
        return Err(format!(
            "Windows could not enumerate mounted drives: {}",
            std::io::Error::last_os_error()
        ));
    }

    let mut roots = Vec::new();
    for index in 0..26 {
        if drive_mask & (1 << index) == 0 {
            continue;
        }
        let root = format!("{}:\\\0", char::from(b'A' + index));
        let wide_root = root.encode_utf16().collect::<Vec<_>>();
        let drive_type = unsafe { GetDriveTypeW(PCWSTR(wide_root.as_ptr())) };
        if drive_type != 1 {
            roots.push(PathBuf::from(&root[..3]));
        }
    }
    Ok(roots)
}

#[cfg(not(target_os = "windows"))]
fn mounted_drive_roots() -> Result<Vec<PathBuf>, String> {
    Ok(Vec::new())
}

fn package_manifest(path: &Path) -> Result<Option<String>, String> {
    for candidate in ["AppxManifest.xml", "Content\\AppxManifest.xml"] {
        match fs::read_to_string(path.join(candidate)) {
            Ok(contents) => return Ok(Some(contents)),
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
            Err(error) => {
                return Err(format!("Unable to inspect package manifest: {error}"));
            }
        }
    }
    Ok(None)
}

fn package_attribute(manifest: &str, attribute: &str) -> Option<String> {
    let manifest = manifest.trim_start_matches('\u{feff}');
    let start = manifest.to_ascii_lowercase().find("<identity")?;
    let end = manifest[start..].find('>')? + start;
    let identity = &manifest[start..end];
    let attribute_start = identity
        .to_ascii_lowercase()
        .find(&attribute.to_ascii_lowercase())?
        + attribute.len();
    let after_name = &identity[attribute_start..];
    let after_equals = after_name.trim_start().strip_prefix('=')?.trim_start();
    let quote = after_equals.chars().next()?;
    if quote != '"' && quote != '\'' {
        return None;
    }
    let value = &after_equals[1..];
    Some(value[..value.find(quote)?].to_string())
}

fn xml_element_attribute(xml: &str, element: &str, attribute: &str) -> Option<String> {
    let lower = xml.to_ascii_lowercase();
    let needle = format!("<{}", element.to_ascii_lowercase());
    let mut search_from = 0;
    let after_name = loop {
        let start = lower[search_from..].find(&needle)? + search_from;
        let end = start + needle.len();
        if lower[end..]
            .chars()
            .next()
            .map(|character| character.is_whitespace() || character == '>' || character == '/')
            .unwrap_or(false)
        {
            break end;
        }
        search_from = end;
    };
    let end = lower[after_name..].find('>')? + after_name;
    let attributes = &xml[after_name..end];
    let bytes = attributes.as_bytes();
    let mut cursor = 0;
    while cursor < bytes.len() {
        while cursor < bytes.len() && (bytes[cursor].is_ascii_whitespace() || bytes[cursor] == b'/')
        {
            cursor += 1;
        }
        let name_start = cursor;
        while cursor < bytes.len()
            && !bytes[cursor].is_ascii_whitespace()
            && bytes[cursor] != b'='
            && bytes[cursor] != b'/'
        {
            cursor += 1;
        }
        if name_start == cursor {
            break;
        }
        let name = &attributes[name_start..cursor];
        while cursor < bytes.len() && bytes[cursor].is_ascii_whitespace() {
            cursor += 1;
        }
        if cursor >= bytes.len() || bytes[cursor] != b'=' {
            continue;
        }
        cursor += 1;
        while cursor < bytes.len() && bytes[cursor].is_ascii_whitespace() {
            cursor += 1;
        }
        if cursor >= bytes.len() || (bytes[cursor] != b'"' && bytes[cursor] != b'\'') {
            continue;
        }
        let quote = bytes[cursor] as char;
        cursor += 1;
        let value_start = cursor;
        while cursor < bytes.len() && bytes[cursor] != quote as u8 {
            cursor += 1;
        }
        if name.eq_ignore_ascii_case(attribute) && cursor < bytes.len() {
            return Some(attributes[value_start..cursor].to_string());
        }
        cursor += usize::from(cursor < bytes.len());
    }
    None
}

fn xml_element_text(xml: &str, element: &str) -> Option<String> {
    let lower = xml.to_ascii_lowercase();
    let start = lower.find(&format!("<{}>", element.to_ascii_lowercase()))?;
    let value_start = start + element.len() + 2;
    let end =
        lower[value_start..].find(&format!("</{}>", element.to_ascii_lowercase()))? + value_start;
    let value = xml[value_start..end].trim();
    (!value.is_empty()).then(|| value.to_string())
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "PascalCase")]
struct ExecutableVersionMetadata {
    product_name: Option<String>,
    product_version: Option<String>,
}

fn executable_product_version(path: &Path) -> Result<Option<String>, String> {
    #[cfg(target_os = "windows")]
    {
        let escaped_path = path.to_string_lossy().replace('\'', "''");
        let script = format!(
            "$ErrorActionPreference='Stop'; $metadata=[Diagnostics.FileVersionInfo]::GetVersionInfo('{escaped_path}'); [pscustomobject]@{{ProductName=$metadata.ProductName;ProductVersion=$metadata.ProductVersion}} | ConvertTo-Json -Compress"
        );
        let output = Command::new("powershell.exe")
            .args(["-NoProfile", "-NonInteractive", "-Command", &script])
            .output()
            .map_err(|error| format!("Unable to read game executable version metadata: {error}"))?;
        if !output.status.success() {
            return Err(format!(
                "Unable to read game executable version metadata: {}",
                String::from_utf8_lossy(&output.stderr).trim()
            ));
        }
        let metadata: ExecutableVersionMetadata = serde_json::from_slice(&output.stdout)
            .map_err(|error| format!("Invalid game executable version metadata: {error}"))?;
        if metadata
            .product_name
            .as_deref()
            .map(|name| !name.eq_ignore_ascii_case("Minecraft"))
            .unwrap_or(true)
        {
            return Err("The game executable metadata does not identify Minecraft.".to_string());
        }
        return Ok(metadata
            .product_version
            .map(|version| version.trim().to_string())
            .filter(|version| !version.is_empty()));
    }

    #[cfg(not(target_os = "windows"))]
    {
        let _ = path;
        Ok(None)
    }
}

fn is_minecraft_manifest(manifest: &str) -> bool {
    package_attribute(manifest, "Name")
        .map(|name| {
            matches!(
                name.as_str(),
                "Microsoft.MinecraftUWP" | "Microsoft.MinecraftWindowsBeta"
            )
        })
        .unwrap_or(false)
}

fn inspect_gdk_candidate(
    path: &Path,
    packages: &[RegisteredPackage],
    source: &str,
) -> Option<Installation> {
    let content = path.join("Content");
    let metadata_dir = if content.join("MicrosoftGame.Config").is_file() {
        content.as_path()
    } else if path.join("MicrosoftGame.Config").is_file() {
        path
    } else {
        return None;
    };
    let config_path = metadata_dir.join("MicrosoftGame.Config");

    let mut result = Installation {
        id: installation_id(path),
        kind: "gdk".to_string(),
        runtime: "GDK".to_string(),
        display_name: "Minecraft for Windows".to_string(),
        version: None,
        package_version: None,
        package_name: None,
        path: path.to_string_lossy().into_owned(),
        source: source.to_string(),
        status: InstallationStatus::DirectoryFound,
        launchable: false,
        executable_path: None,
        package_identity: None,
        application_id: None,
        title_id: None,
        message: None,
    };

    let config = match fs::read_to_string(&config_path) {
        Ok(contents) => contents,
        Err(error) => {
            result.message = Some(format!("Unable to read GDK package metadata: {error}"));
            return Some(result);
        }
    };
    let name = package_attribute(&config, "Name");
    let version = package_attribute(&config, "Version");
    let publisher = package_attribute(&config, "Publisher");
    let title_id = xml_element_text(&config, "TitleId");
    let display_name = xml_element_attribute(&config, "ShellVisuals", "DefaultDisplayName");
    result.package_name = name.clone();
    result.package_version = version.clone();
    result.version = version.clone();
    result.title_id = title_id.clone();
    if let Some(display_name) = display_name {
        result.display_name = display_name;
    }

    let manifest_path = metadata_dir.join("AppxManifest.xml");
    let manifest = match fs::read_to_string(&manifest_path) {
        Ok(contents) => contents,
        Err(error) => {
            result.message = Some(format!("The GDK package manifest is unavailable: {error}"));
            return Some(result);
        }
    };
    let manifest_name = package_attribute(&manifest, "Name");
    let manifest_version = package_attribute(&manifest, "Version");
    let manifest_publisher = package_attribute(&manifest, "Publisher");
    let application_id = xml_element_attribute(&manifest, "Application", "Id");
    let activation_executable = xml_element_attribute(&manifest, "Application", "Executable");
    let game_executable = xml_element_attribute(&config, "Executable", "Name");
    let target_device = xml_element_attribute(&config, "Executable", "TargetDeviceFamily");
    let game_executable_id = xml_element_attribute(&config, "Executable", "Id");

    let expected_identity = name
        .as_deref()
        .map(|name| {
            matches!(
                name,
                "Microsoft.MinecraftUWP" | "Microsoft.MinecraftWindowsBeta"
            )
        })
        .unwrap_or(false)
        && name == manifest_name
        && version.is_some()
        && version == manifest_version
        && publisher.is_some()
        && publisher == manifest_publisher
        && title_id.is_some();
    if !expected_identity {
        result.message = Some(
            "GDK metadata was found, but its package identity could not be verified.".to_string(),
        );
        return Some(result);
    }

    let (Some(application_id), Some(activation_executable), Some(game_executable)) =
        (application_id, activation_executable, game_executable)
    else {
        result.message = Some(
            "GDK metadata does not declare the required Windows application entry.".to_string(),
        );
        return Some(result);
    };
    if target_device.as_deref() != Some("PC")
        || game_executable_id.as_deref().unwrap_or_default().is_empty()
        || Path::new(&activation_executable).file_name()
            != Some(std::ffi::OsStr::new(&activation_executable))
        || Path::new(&game_executable).file_name() != Some(std::ffi::OsStr::new(&game_executable))
    {
        result.message =
            Some("GDK metadata does not describe a valid Windows PC game executable.".to_string());
        return Some(result);
    }

    let activation_path = metadata_dir.join(&activation_executable);
    let game_path = content.join(&game_executable);
    result.executable_path = Some(game_path.to_string_lossy().into_owned());
    if !activation_path.is_file() || !game_path.is_file() {
        result.message =
            Some("The GDK game executable or Windows activation helper is missing.".to_string());
        result.status = InstallationStatus::Recognized;
        return Some(result);
    }

    let registered = packages.iter().find(|package| {
        Some(package.name.as_str()) == name.as_deref()
            && Some(package.version.as_str()) == version.as_deref()
            && Some(package.publisher.as_str()) == publisher.as_deref()
            && package.signature_kind.eq_ignore_ascii_case("Store")
            && package
                .application_ids
                .iter()
                .any(|id| id == &application_id)
    });
    if let Some(package) = registered {
        result.package_identity = Some(package.package_family_name.clone());
        result.application_id = Some(application_id);
        match executable_product_version(&game_path) {
            Ok(Some(product_version)) => result.version = Some(product_version),
            Ok(None) => {}
            Err(error) => {
                result.message = Some(format!(
                    "Windows confirms the signed GDK package and activation entry, but {error} The package version is {}.",
                    version.as_deref().unwrap_or("unknown")
                ));
            }
        }
        result.status = InstallationStatus::ValidatedLaunchable;
        result.launchable = true;
        if result.message.is_none() {
            result.message = Some(format!(
                "Windows confirms the signed GDK package, game executable, and activation entry (package version {}).",
                version.as_deref().unwrap_or("unknown")
            ));
        }
    } else {
        result.application_id = Some(application_id);
        result.status = InstallationStatus::Recognized;
        result.message = Some(
            "GDK game files and package metadata are present, but no matching signed Windows package registration was found."
                .to_string(),
        );
    }
    Some(result)
}

fn find_game_executable(root: &Path) -> Result<Option<PathBuf>, String> {
    let is_game_executable = |name: &std::ffi::OsStr| {
        matches!(
            name.to_string_lossy().to_ascii_lowercase().as_str(),
            "minecraft.windows.exe" | "minecraft.exe"
        )
    };

    let entries = fs::read_dir(root)
        .map_err(|error| format!("Unable to inspect the selected directory: {error}"))?;
    for entry in entries {
        let entry =
            entry.map_err(|error| format!("Unable to inspect the selected directory: {error}"))?;
        if entry
            .file_type()
            .map_err(|error| format!("Unable to inspect the selected directory: {error}"))?
            .is_file()
            && is_game_executable(&entry.file_name())
        {
            return Ok(Some(entry.path()));
        }
    }

    let content = root.join("Content");
    match fs::metadata(&content) {
        Ok(metadata) if metadata.is_dir() => {}
        Ok(_) => return Ok(None),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(format!("Unable to inspect game content: {error}")),
    }

    let mut pending = vec![(content, 0usize)];
    while let Some((directory, depth)) = pending.pop() {
        if depth > 8 {
            continue;
        }
        let entries = match fs::read_dir(&directory) {
            Ok(entries) => entries,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => continue,
            Err(error) => {
                return Err(format!("Unable to inspect game content: {error}"));
            }
        };
        for entry in entries {
            let entry =
                entry.map_err(|error| format!("Unable to inspect game content: {error}"))?;
            let file_type = entry
                .file_type()
                .map_err(|error| format!("Unable to inspect game content: {error}"))?;
            if file_type.is_file() && is_game_executable(&entry.file_name()) {
                return Ok(Some(entry.path()));
            }
            if file_type.is_dir() && depth < 8 {
                pending.push((entry.path(), depth + 1));
            }
        }
    }
    Ok(None)
}

fn inspect_path(path: &Path, source: &str, package: Option<&RegisteredPackage>) -> Installation {
    let mut result = Installation {
        id: installation_id(path),
        kind: if package.is_some() {
            "legacy_uwp".to_string()
        } else {
            "xbox_games".to_string()
        },
        runtime: if package.is_some() {
            "Legacy Windows package".to_string()
        } else {
            "Unverified XboxGames folder".to_string()
        },
        display_name: if package
            .map(|item| item.name == "Microsoft.MinecraftWindowsBeta")
            .unwrap_or(false)
        {
            "Minecraft Preview".to_string()
        } else {
            "Minecraft for Windows".to_string()
        },
        version: package.map(|item| item.version.clone()),
        package_version: package.map(|item| item.version.clone()),
        package_name: package.map(|item| item.name.clone()),
        path: path.to_string_lossy().into_owned(),
        source: source.to_string(),
        status: InstallationStatus::NotFound,
        launchable: false,
        executable_path: None,
        package_identity: package.map(|item| item.package_family_name.clone()),
        application_id: package.and_then(|item| item.application_ids.first().cloned()),
        title_id: None,
        message: None,
    };

    let metadata = match fs::metadata(path) {
        Ok(metadata) => metadata,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
            result.message = Some("The installation directory is not available.".to_string());
            return result;
        }
        Err(error) => {
            result.status = InstallationStatus::DirectoryFound;
            result.message = Some(format!(
                "Unable to access the installation directory: {error}"
            ));
            return result;
        }
    };
    result.status = InstallationStatus::DirectoryFound;
    if !metadata.is_dir() {
        result.message = Some("The selected path is not a directory.".to_string());
        return result;
    }

    let registered = package
        .map(|item| !item.package_family_name.is_empty() && !item.application_ids.is_empty())
        .unwrap_or(false);
    let manifest = match package_manifest(path) {
        Ok(manifest) => manifest,
        Err(_error) if registered => None,
        Err(error) => {
            result.message = Some(error);
            return result;
        }
    };
    let manifest_identity = manifest
        .as_deref()
        .map(is_minecraft_manifest)
        .unwrap_or(false);
    let executable = match find_game_executable(path) {
        Ok(found) => found,
        Err(error) => {
            if registered {
                result.status = InstallationStatus::ValidatedLaunchable;
                result.launchable = true;
                result.message = Some(
                    "Windows confirms this Minecraft package and its application entry; package files are not readable."
                        .to_string(),
                );
                return result;
            }
            result.message = Some(error);
            return result;
        }
    };
    result.executable_path = executable
        .as_ref()
        .map(|path| path.to_string_lossy().into_owned());

    if registered || (manifest_identity && executable.is_some()) {
        result.status = if registered {
            result.launchable = true;
            InstallationStatus::ValidatedLaunchable
        } else {
            InstallationStatus::Recognized
        };
        result.message = if registered {
            Some("Windows confirms this Minecraft package and its application entry.".to_string())
        } else {
            Some("A Minecraft package manifest and game executable were found.".to_string())
        };
        if result.version.is_none() {
            result.version = manifest
                .as_deref()
                .and_then(|contents| package_attribute(contents, "Version"));
        }
    } else if executable.is_some() {
        result.status = InstallationStatus::Recognized;
        result.message = Some(
            "A Minecraft executable was found, but its package identity could not be confirmed."
                .to_string(),
        );
    } else {
        result.message = Some(
            "The directory exists, but no Minecraft package manifest or recognized executable was found."
                .to_string(),
        );
    }
    result
}

fn discovery_status(installations: &[Installation]) -> InstallationStatus {
    if installations
        .iter()
        .all(|item| item.status == InstallationStatus::NotFound)
    {
        InstallationStatus::NotFound
    } else if installations
        .iter()
        .any(|item| item.status == InstallationStatus::ValidatedLaunchable)
    {
        InstallationStatus::ValidatedLaunchable
    } else if installations
        .iter()
        .any(|item| item.status == InstallationStatus::Recognized)
    {
        InstallationStatus::Recognized
    } else {
        InstallationStatus::DirectoryFound
    }
}

fn scan_xbox_games_roots(roots: &[PathBuf], packages: &[RegisteredPackage]) -> Vec<Installation> {
    roots
        .iter()
        .map(|root| root.join("XboxGames").join("Minecraft for Windows"))
        .map(|path| {
            inspect_gdk_candidate(&path, packages, "XboxGames GDK installation")
                .unwrap_or_else(|| inspect_path(&path, "XboxGames folder", None))
        })
        .filter(|installation| installation.status != InstallationStatus::NotFound)
        .collect()
}

pub fn discover() -> DiscoveryResult {
    let mut installations = Vec::new();
    let mut notes = vec![
        "Discovery is read-only and checks the XboxGames layout on all mounted drive letters."
            .to_string(),
        "Modern GDK status requires matching MicrosoftGame.Config, executable metadata, and a signed Windows package registration."
            .to_string(),
        "Legacy Windows package registrations are reported separately from GDK installs; protected files are never modified."
            .to_string(),
    ];

    match registered_packages() {
        Ok(packages) => {
            match mounted_drive_roots() {
                Ok(roots) => installations.extend(scan_xbox_games_roots(&roots, &packages)),
                Err(error) => notes.push(error),
            }

            for package in &packages {
                let path = PathBuf::from(&package.install_location);
                let gdk_registration =
                    inspect_gdk_candidate(&path, &packages, "Windows GDK package registration");
                if let Some(gdk) = gdk_registration {
                    if installations.iter().any(|item| {
                        item.kind == "gdk"
                            && item.package_name == gdk.package_name
                            && item.package_version == gdk.package_version
                    }) {
                        continue;
                    }
                    installations.push(gdk);
                    continue;
                }

                let installation =
                    inspect_path(&path, "Legacy Windows package registration", Some(package));
                if let Some(existing) = installations
                    .iter_mut()
                    .find(|item| item.id == installation.id)
                {
                    *existing = installation;
                } else {
                    installations.push(installation);
                }
            }
        }
        Err(error) => {
            notes.push(error);
            match mounted_drive_roots() {
                Ok(roots) => installations.extend(scan_xbox_games_roots(&roots, &[])),
                Err(error) => notes.push(error),
            }
        }
    }

    if installations.is_empty() {
        notes.push("No Minecraft for Windows installation was found.".to_string());
    }
    installations.sort_by(|left, right| {
        let priority = |item: &Installation| match item.kind.as_str() {
            "gdk" => 0,
            "legacy_uwp" => 1,
            _ => 2,
        };
        priority(left)
            .cmp(&priority(right))
            .then_with(|| left.path.cmp(&right.path))
    });

    DiscoveryResult {
        status: discovery_status(&installations),
        installations,
        scanned_at: chrono::Utc::now().to_rfc3339(),
        notes,
    }
}

fn validate_saved_paths(
    saved: &[StoredInstallation],
    packages: &[RegisteredPackage],
    package_warning: Option<&str>,
) -> Vec<Installation> {
    saved
        .iter()
        .map(|item| {
            let path = PathBuf::from(&item.path);
            let package = find_package(&path, packages);
            let mut installation =
                inspect_gdk_candidate(&path, packages, "Manually selected GDK location")
                    .unwrap_or_else(|| inspect_path(&path, "Manually selected location", package));
            if let Some(warning) = package_warning {
                let message = installation.message.take().unwrap_or_default();
                installation.message = Some(format!(
                    "{message} Windows package registration could not be checked: {warning}"
                ));
            }
            installation
        })
        .collect()
}

pub fn saved(app: &AppHandle) -> Result<Vec<Installation>, String> {
    let saved = read_saved_paths(app)?;
    let (packages, warning) = match registered_packages() {
        Ok(packages) => (packages, None),
        Err(error) => (Vec::new(), Some(error)),
    };
    Ok(validate_saved_paths(&saved, &packages, warning.as_deref()))
}

fn validate_manual_path(
    path: &Path,
    packages: &[RegisteredPackage],
) -> Result<Installation, String> {
    let package = find_package(path, packages);
    let installation = inspect_gdk_candidate(path, packages, "Manually selected GDK location")
        .unwrap_or_else(|| inspect_path(path, "Manually selected location", package));
    if matches!(
        installation.status,
        InstallationStatus::NotFound | InstallationStatus::DirectoryFound
    ) {
        return Err(format!(
            "This directory is not a valid Minecraft for Windows installation. {}",
            installation
                .message
                .as_deref()
                .unwrap_or("Validation failed.")
        ));
    }
    Ok(installation)
}

pub fn select_and_add(app: &AppHandle) -> Result<Option<Installation>, String> {
    let Some(selection) = app.dialog().file().blocking_pick_folder() else {
        return Ok(None);
    };
    let path = selection
        .into_path()
        .map_err(|error| format!("Unable to read the selected directory: {error}"))?;
    let (packages, warning) = match registered_packages() {
        Ok(packages) => (packages, None),
        Err(error) => (Vec::new(), Some(error)),
    };
    let mut installation = validate_manual_path(&path, &packages)?;
    if let Some(warning) = warning {
        let message = installation.message.take().unwrap_or_default();
        installation.message = Some(format!(
            "{message} Windows package registration could not be checked: {warning}"
        ));
    }

    let mut saved = read_saved_paths(app)?;
    if !saved
        .iter()
        .any(|item| installation_id(Path::new(&item.path)) == installation.id)
    {
        saved.push(StoredInstallation {
            path: installation.path.clone(),
        });
        write_saved_paths(app, &saved)?;
    }
    Ok(Some(installation))
}

pub fn remove_saved(app: &AppHandle, id: &str) -> Result<Vec<Installation>, String> {
    let mut saved = read_saved_paths(app)?;
    let original_len = saved.len();
    saved.retain(|item| installation_id(Path::new(&item.path)) != id);
    if saved.len() == original_len {
        return Err("The saved Minecraft installation was not found.".to_string());
    }
    write_saved_paths(app, &saved)?;
    self::saved(app)
}

pub fn check_saved(app: &AppHandle, id: &str) -> Result<Installation, String> {
    self::saved(app)?
        .into_iter()
        .find(|item| item.id == id)
        .ok_or_else(|| "The saved Minecraft installation was not found.".to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU64, Ordering};

    static NEXT_DIRECTORY: AtomicU64 = AtomicU64::new(0);

    struct TestDirectory(PathBuf);

    impl TestDirectory {
        fn new() -> Self {
            let id = NEXT_DIRECTORY.fetch_add(1, Ordering::Relaxed);
            let path = std::env::temp_dir().join(format!(
                "aqua-installation-test-{}-{id}",
                std::process::id()
            ));
            fs::create_dir_all(&path).expect("create isolated test directory");
            Self(path)
        }

        fn path(&self) -> &Path {
            &self.0
        }
    }

    impl Drop for TestDirectory {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn create_test_installation(root: &Path) -> PathBuf {
        let installation = root.join("XboxGames").join("Minecraft for Windows");
        fs::create_dir_all(installation.join("Content\\Game")).expect("create game content");
        fs::write(
            installation.join("AppxManifest.xml"),
            r#"<Package><Identity Name="Microsoft.MinecraftUWP" Version="1.2.3.4" /></Package>"#,
        )
        .expect("write test manifest");
        fs::write(
            installation.join("Content\\Game\\Minecraft.Windows.exe"),
            b"test-only executable marker",
        )
        .expect("write test executable marker");
        installation
    }

    #[test]
    fn discovers_the_expected_installation_on_any_drive_root() {
        let c_drive = TestDirectory::new();
        let d_drive = TestDirectory::new();
        let other_drive = TestDirectory::new();
        create_test_installation(c_drive.path());
        let d_install = create_test_installation(d_drive.path());
        create_test_installation(other_drive.path());

        let roots = [
            c_drive.path().to_path_buf(),
            d_drive.path().to_path_buf(),
            other_drive.path().to_path_buf(),
        ];
        let installations = scan_xbox_games_roots(&roots, &[]);

        assert_eq!(installations.len(), 3);
        assert!(installations
            .iter()
            .all(|item| item.status == InstallationStatus::Recognized));
        assert!(installations
            .iter()
            .any(|item| item.path == d_install.to_string_lossy()));
    }

    #[test]
    fn empty_or_missing_directory_is_not_recognized() {
        let root = TestDirectory::new();
        let empty = root.path().join("XboxGames").join("Minecraft for Windows");
        fs::create_dir_all(&empty).expect("create empty candidate");

        let empty_install = inspect_path(&empty, "test", None);
        let missing_install = inspect_path(&root.path().join("missing"), "test", None);

        assert_eq!(empty_install.status, InstallationStatus::DirectoryFound);
        assert_eq!(missing_install.status, InstallationStatus::NotFound);
        assert_eq!(discovery_status(&[]), InstallationStatus::NotFound);
        assert!(scan_xbox_games_roots(&[root.path().join("unavailable-drive")], &[]).is_empty());
        assert!(validate_manual_path(&empty, &[])
            .expect_err("empty directory must be rejected")
            .contains("no Minecraft package manifest"));
    }

    #[test]
    fn validates_recognizable_game_content_and_version() {
        let root = TestDirectory::new();
        let installation = create_test_installation(root.path());

        let result = inspect_path(&installation, "test", None);

        assert_eq!(result.status, InstallationStatus::Recognized);
        assert_eq!(result.version.as_deref(), Some("1.2.3.4"));
        assert!(!result.launchable);
    }

    #[test]
    fn registered_package_with_application_entry_is_launchable() {
        let root = TestDirectory::new();
        let installation = create_test_installation(root.path());
        let package = RegisteredPackage {
            name: "Microsoft.MinecraftUWP".to_string(),
            install_location: installation.to_string_lossy().into_owned(),
            package_family_name: "Microsoft.MinecraftUWP_test".to_string(),
            version: "1.2.3.4".to_string(),
            publisher: "CN=Microsoft Corporation".to_string(),
            signature_kind: "Store".to_string(),
            application_ids: vec!["App".to_string()],
        };

        let result = inspect_path(&installation, "test", Some(&package));

        assert_eq!(result.status, InstallationStatus::ValidatedLaunchable);
        assert!(result.launchable);
    }

    #[test]
    fn validates_gdk_identity_executables_and_matching_store_registration() {
        let root = TestDirectory::new();
        let installation = root.path().join("XboxGames").join("Minecraft for Windows");
        let content = installation.join("Content");
        fs::create_dir_all(&content).expect("create GDK content");
        fs::write(
            content.join("MicrosoftGame.Config"),
            r#"<Game><Identity Name="Microsoft.MinecraftUWP" Publisher="CN=Microsoft Corporation" Version="1.2.3.4" /><TitleId>35760C07</TitleId><ShellVisuals DefaultDisplayName="Minecraft for Windows" /><Executable Name="Minecraft.Windows.exe" TargetDeviceFamily="PC" Id="Game" /></Game>"#,
        )
        .expect("write GDK metadata");
        fs::write(
            content.join("AppxManifest.xml"),
            r#"<Package><Identity Name="Microsoft.MinecraftUWP" Publisher="CN=Microsoft Corporation" Version="1.2.3.4" /><Applications><Application Id="Game" Executable="GameLaunchHelper.exe" EntryPoint="Windows.FullTrustApplication" /></Applications></Package>"#,
        )
        .expect("write GDK package manifest");
        fs::write(content.join("GameLaunchHelper.exe"), b"helper")
            .expect("write activation helper");
        fs::write(content.join("Minecraft.Windows.exe"), b"game").expect("write game executable");
        let package = RegisteredPackage {
            name: "Microsoft.MinecraftUWP".to_string(),
            install_location: "C:\\WindowsApps\\Minecraft".to_string(),
            package_family_name: "Microsoft.MinecraftUWP_8wekyb3d8bbwe".to_string(),
            version: "1.2.3.4".to_string(),
            publisher: "CN=Microsoft Corporation".to_string(),
            signature_kind: "Store".to_string(),
            application_ids: vec!["Game".to_string()],
        };

        let found = inspect_gdk_candidate(&installation, &[package.clone()], "test")
            .expect("GDK metadata should be recognized");

        assert_eq!(found.kind, "gdk");
        assert_eq!(
            found.status,
            InstallationStatus::ValidatedLaunchable,
            "{:?}",
            found.message
        );
        assert!(found.launchable);
        assert_eq!(found.package_version.as_deref(), Some("1.2.3.4"));
        assert_eq!(found.title_id.as_deref(), Some("35760C07"));
        assert_eq!(found.application_id.as_deref(), Some("Game"));
        assert_eq!(
            found.package_identity.as_deref(),
            Some("Microsoft.MinecraftUWP_8wekyb3d8bbwe")
        );

        let mut mismatched_package = package;
        mismatched_package.version = "1.2.3.5".to_string();
        let mismatched = inspect_gdk_candidate(&installation, &[mismatched_package], "test")
            .expect("GDK metadata should remain recognized");
        assert_eq!(mismatched.status, InstallationStatus::Recognized);
        assert!(!mismatched.launchable);
    }

    #[cfg(target_os = "windows")]
    #[test]
    #[ignore = "requires an installed, signed Minecraft for Windows GDK package"]
    fn detects_the_installed_minecraft_gdk_runtime() {
        let discovery = discover();
        let installation = discovery
            .installations
            .iter()
            .find(|installation| installation.kind == "gdk" && installation.launchable)
            .expect("a validated Minecraft GDK installation should be detected");

        assert_eq!(installation.version.as_deref(), Some("1.26.65.1"));
        assert_eq!(installation.package_version.as_deref(), Some("1.26.6501.0"));
        assert_eq!(installation.application_id.as_deref(), Some("Game"));
        assert!(installation.path.to_ascii_lowercase().contains("xboxgames"));
        assert!(installation
            .executable_path
            .as_deref()
            .map(Path::new)
            .map(Path::is_file)
            .unwrap_or(false));
    }

    #[cfg(target_os = "windows")]
    #[test]
    #[ignore = "requires an installed, signed Minecraft for Windows GDK package"]
    fn resolves_the_registered_gdk_activation_entry() {
        let target = windows_activation_target(None)
            .expect("Windows should resolve the validated GDK package activation entry");

        assert_eq!(
            target.package_family_name,
            "Microsoft.MinecraftUWP_8wekyb3d8bbwe"
        );
        assert_eq!(target.application_id, "Game");
        assert!(target
            .install_location
            .to_ascii_lowercase()
            .contains("xboxgames"));
    }

    #[test]
    fn saved_entries_can_be_revalidated_and_removed() {
        let root = TestDirectory::new();
        let installation = create_test_installation(root.path());
        let file = root
            .path()
            .join("app-data")
            .join("minecraft-installations.json");
        let saved = vec![StoredInstallation {
            path: installation.to_string_lossy().into_owned(),
        }];
        write_saved_paths_at(&file, &saved).expect("persist saved locations");

        let restored_from_disk = read_saved_paths_at(&file).expect("restore saved locations");
        let restored = validate_saved_paths(&restored_from_disk, &[], None);
        assert_eq!(restored.len(), 1);
        assert_eq!(restored[0].status, InstallationStatus::Recognized);

        let disconnected = validate_saved_paths(
            &[StoredInstallation {
                path: root
                    .path()
                    .join("removed-drive")
                    .to_string_lossy()
                    .into_owned(),
            }],
            &[],
            None,
        );
        assert_eq!(disconnected[0].status, InstallationStatus::NotFound);

        let retained = restored_from_disk
            .into_iter()
            .filter(|item| installation_id(Path::new(&item.path)) != restored[0].id)
            .collect::<Vec<_>>();
        write_saved_paths_at(&file, &retained).expect("remove saved location");
        assert!(read_saved_paths_at(&file)
            .expect("read locations after removal")
            .is_empty());
    }
}
