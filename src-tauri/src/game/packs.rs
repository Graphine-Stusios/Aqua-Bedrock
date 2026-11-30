use chrono::Utc;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::HashSet;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::path::{Component, Path, PathBuf};
use std::process::Command;
use zip::ZipArchive;

const MAX_ARCHIVE_ENTRIES: usize = 50_000;
const MAX_ARCHIVE_BYTES: u64 = 8 * 1024 * 1024 * 1024;
const MAX_ARCHIVE_DEPTH: usize = 32;

#[derive(Debug, Serialize)]
pub struct BedrockPack {
    pub name: String,
    pub pack_type: String,
    pub version: String,
    pub author: Option<String>,
    pub path: String,
    pub status: String,
    pub manifest_path: String,
    pub uuid: Option<String>,
    pub activation_status: String,
    pub error: Option<String>,
}

#[derive(Debug, Serialize)]
pub struct PackScanResult {
    pub packs: Vec<BedrockPack>,
    pub worlds: Vec<BedrockWorld>,
    pub folder: String,
    pub scanned_at: String,
}

#[derive(Debug, Serialize)]
pub struct BedrockWorld {
    pub name: String,
    pub path: String,
    pub active_behavior_pack_uuids: Vec<String>,
    pub behavior_config_error: Option<String>,
}

#[derive(Debug, Serialize)]
pub struct PackImportResult {
    pub ok: bool,
    pub message: String,
    pub imported_to: Option<String>,
    pub backup_path: Option<String>,
    pub imported_count: usize,
    pub skipped_count: usize,
}

#[derive(Debug, Deserialize)]
struct ManifestHeader {
    name: Option<String>,
    version: Option<Vec<u64>>,
    uuid: Option<String>,
    #[serde(rename = "pack_id_version")]
    pack_id_version: Option<Vec<u64>>,
}

#[derive(Debug, Deserialize)]
struct PackModule {
    #[serde(rename = "type")]
    module_type: Option<String>,
}

#[derive(Debug, Deserialize)]
struct PackManifest {
    header: Option<ManifestHeader>,
    #[serde(default)]
    modules: Vec<PackModule>,
    metadata: Option<MetadataManifest>,
}

#[derive(Debug, Deserialize)]
struct MetadataManifest {
    authors: Option<Vec<String>>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
enum PackKind {
    Resource,
    Behavior,
    Skin,
}

impl PackKind {
    fn folder_name(&self) -> &'static str {
        match self {
            Self::Resource => "resource_packs",
            Self::Behavior => "behavior_packs",
            Self::Skin => "skin_packs",
        }
    }

    fn display_name(&self) -> &'static str {
        match self {
            Self::Resource => "Resource pack",
            Self::Behavior => "Behavior pack",
            Self::Skin => "Skin pack",
        }
    }
}

#[derive(Debug)]
struct ValidatedPack {
    name: String,
    uuid: String,
    version: Vec<u64>,
    kind: PackKind,
    author: Option<String>,
    source_dir: PathBuf,
}

#[derive(Default)]
struct ExtractionBudget {
    entries: usize,
    bytes: u64,
}

fn detect_pack_root() -> Option<PathBuf> {
    if let Some(roaming) = dirs::data_dir() {
        let creator_root = roaming
            .join("Minecraft Bedrock")
            .join("games")
            .join("com.mojang");
        if creator_root.exists() {
            return Some(creator_root);
        }
    }

    let mut possible = Vec::new();
    if let Some(local) = dirs::data_local_dir() {
        possible.push(local.join("Packages"));
    }
    if let Some(home) = dirs::home_dir() {
        possible.push(home.join("AppData\\Local\\Packages"));
    }

    for candidate in possible {
        for package_family in [
            "Microsoft.MinecraftUWP_8wekyb3d8bbwe",
            "Microsoft.MinecraftWindowsBeta_8wekyb3d8bbwe",
        ] {
            for pack_dir in ["behavior_packs", "resource_packs", "skin_packs"] {
                let path = candidate
                    .join(package_family)
                    .join("LocalState")
                    .join("games")
                    .join("com.mojang")
                    .join(pack_dir);
                if path.exists() {
                    return Some(path.parent().unwrap_or(&path).to_path_buf());
                }
            }
        }
    }

    None
}

fn fallback_pack_root() -> PathBuf {
    dirs::data_dir()
        .unwrap_or_else(|| {
            dirs::home_dir()
                .unwrap_or_else(|| PathBuf::from("C:\\Users\\Default"))
                .join("AppData\\Roaming")
        })
        .join("Minecraft Bedrock")
        .join("games")
        .join("com.mojang")
}

fn read_manifest(path: &Path) -> Result<PackManifest, String> {
    let content = fs::read_to_string(path)
        .map_err(|error| format!("Unable to read manifest {}: {error}", path.display()))?;
    serde_json::from_str(&content)
        .map_err(|error| format!("Invalid manifest in {}: {error}", path.display()))
}

fn validate_manifest(path: &Path) -> Result<ValidatedPack, String> {
    let manifest = read_manifest(path)?;
    let header = manifest
        .header
        .ok_or_else(|| format!("Manifest {} is missing its header.", path.display()))?;
    let uuid = header
        .uuid
        .filter(|value| super::is_guid(value))
        .ok_or_else(|| format!("Manifest {} has a missing or invalid UUID.", path.display()))?
        .to_ascii_lowercase();
    let version = header
        .version
        .or(header.pack_id_version)
        .filter(|parts| parts.len() == 3)
        .ok_or_else(|| {
            format!(
                "Manifest {} must provide a three-part pack version.",
                path.display()
            )
        })?;

    let mut has_resource_module = false;
    let mut has_behavior_module = false;
    let mut has_skin_module = false;
    for module in manifest.modules {
        match module.module_type.as_deref() {
            Some("resources") => has_resource_module = true,
            Some("data") | Some("script") => has_behavior_module = true,
            Some("skin_pack") => has_skin_module = true,
            _ => {}
        }
    }
    let kind = match (has_resource_module, has_behavior_module, has_skin_module) {
        (true, false, false) => PackKind::Resource,
        (false, true, false) => PackKind::Behavior,
        (false, false, true) => PackKind::Skin,
        _ => {
            return Err(format!(
                "Manifest {} must contain modules for exactly one supported pack type.",
                path.display()
            ));
        }
    };

    let source_dir = path
        .parent()
        .ok_or_else(|| format!("Manifest {} has no parent directory.", path.display()))?
        .to_path_buf();
    let name = header
        .name
        .filter(|value| !value.trim().is_empty())
        .unwrap_or_else(|| {
            source_dir
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .to_string()
        });
    let author = manifest
        .metadata
        .and_then(|metadata| metadata.authors)
        .and_then(|authors| authors.into_iter().find(|author| !author.trim().is_empty()));

    Ok(ValidatedPack {
        name,
        uuid,
        version,
        kind,
        author,
        source_dir,
    })
}

fn version_string(version: &[u64]) -> String {
    version
        .iter()
        .map(u64::to_string)
        .collect::<Vec<_>>()
        .join(".")
}

fn read_global_resource_packs(root: &Path) -> Result<Vec<Value>, String> {
    read_pack_config(&root.join("global_resource_packs.json"))
}

fn read_pack_config(path: &Path) -> Result<Vec<Value>, String> {
    match fs::symlink_metadata(path) {
        Ok(metadata) if metadata.file_type().is_symlink() || !metadata.is_file() => {
            return Err(format!(
                "{} is not a regular configuration file.",
                path.display()
            ));
        }
        Ok(_) => {}
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(error) => return Err(format!("Unable to inspect {}: {error}", path.display())),
    }
    let content = fs::read_to_string(&path)
        .map_err(|error| format!("Unable to read {}: {error}", path.display()))?;
    let value: Value = serde_json::from_str(&content)
        .map_err(|error| format!("Invalid {}: {error}", path.display()))?;
    value
        .as_array()
        .cloned()
        .ok_or_else(|| format!("{} must contain a JSON array.", path.display()))
}

fn is_resource_pack_enabled(entries: &[Value], uuid: &str, version: &[u64]) -> bool {
    entries.iter().any(|entry| {
        entry
            .get("pack_id")
            .and_then(Value::as_str)
            .is_some_and(|id| {
                id.eq_ignore_ascii_case(uuid)
                    && entry
                        .get("version")
                        .and_then(Value::as_array)
                        .is_some_and(|parts| {
                            parts.len() == version.len()
                                && parts
                                    .iter()
                                    .zip(version)
                                    .all(|(part, expected)| part.as_u64() == Some(*expected))
                        })
            })
    })
}

fn summarize_pack(path: &Path, active_resources: &Result<Vec<Value>, String>) -> BedrockPack {
    let manifest_path = path.join("manifest.json");
    let parsed = validate_manifest(&manifest_path);
    match parsed {
        Ok(pack) => {
            let activation_status = match &pack.kind {
                PackKind::Resource => match active_resources {
                    Ok(entries) if is_resource_pack_enabled(entries, &pack.uuid, &pack.version) => {
                        "Enabled".to_string()
                    }
                    Ok(_) => "Disabled".to_string(),
                    Err(_) => "Unavailable".to_string(),
                },
                PackKind::Behavior => "Per-world".to_string(),
                PackKind::Skin => "Unsupported".to_string(),
            };
            let activation_error = if pack.kind == PackKind::Resource {
                active_resources.as_ref().err().cloned()
            } else {
                None
            };
            BedrockPack {
                name: pack.name,
                pack_type: pack.kind.display_name().to_string(),
                version: version_string(&pack.version),
                author: pack.author,
                path: path.display().to_string(),
                status: "Valid".to_string(),
                manifest_path: manifest_path.display().to_string(),
                uuid: Some(pack.uuid),
                activation_status,
                error: activation_error,
            }
        }
        Err(error) => BedrockPack {
            name: path
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .to_string(),
            pack_type: "Unknown".to_string(),
            version: "unknown".to_string(),
            author: None,
            path: path.display().to_string(),
            status: "Invalid".to_string(),
            manifest_path: manifest_path.display().to_string(),
            uuid: None,
            activation_status: "Unavailable".to_string(),
            error: Some(error),
        },
    }
}

pub fn scan_packs() -> PackScanResult {
    let folder = detect_pack_root().unwrap_or_else(fallback_pack_root);
    let active_resources = read_global_resource_packs(&folder);
    let mut packs = Vec::new();

    for pack_group in ["behavior_packs", "resource_packs", "skin_packs"] {
        let pack_root = folder.join(pack_group);
        let Ok(entries) = fs::read_dir(&pack_root) else {
            continue;
        };
        for entry in entries.flatten() {
            let path = entry.path();
            if entry.file_type().is_ok_and(|kind| kind.is_dir()) {
                if path.join("manifest.json").exists() {
                    packs.push(summarize_pack(&path, &active_resources));
                }
            }
        }
    }

    packs.sort_by(|left, right| {
        left.name
            .to_ascii_lowercase()
            .cmp(&right.name.to_ascii_lowercase())
    });

    PackScanResult {
        packs,
        worlds: scan_worlds(&folder),
        folder: folder.display().to_string(),
        scanned_at: Utc::now().to_rfc3339(),
    }
}

pub fn open_pack_folder(folder: String) -> Result<String, String> {
    let path = PathBuf::from(folder);
    if !path.exists() {
        return Err(format!("Folder does not exist: {}", path.display()));
    }

    #[cfg(target_os = "windows")]
    {
        let status = Command::new("explorer.exe")
            .arg(&path)
            .status()
            .map_err(|error| format!("Unable to open folder: {error}"))?;

        if status.success() {
            return Ok(format!("Opened {}", path.display()));
        }
    }

    Ok(format!(
        "Opened {} through the system file explorer.",
        path.display()
    ))
}

fn validate_archive_path(name: &str) -> Result<PathBuf, String> {
    if name.is_empty()
        || name.starts_with('/')
        || name.starts_with('\\')
        || name.contains('\\')
        || name.contains(':')
    {
        return Err(format!("Unsafe archive path: {name}"));
    }
    let trimmed = name.trim_end_matches('/');
    if trimmed.is_empty() {
        return Err(format!("Unsafe archive path: {name}"));
    }
    let relative = PathBuf::from(trimmed);
    for component in relative.components() {
        let Component::Normal(part) = component else {
            return Err(format!("Unsafe archive path: {name}"));
        };
        let part = part.to_string_lossy();
        let stem = part
            .split('.')
            .next()
            .unwrap_or_default()
            .trim_end_matches([' ', '.'])
            .to_ascii_uppercase();
        if part.ends_with([' ', '.'])
            || matches!(stem.as_str(), "CON" | "PRN" | "AUX" | "NUL")
            || ["COM", "LPT"].iter().any(|prefix| {
                stem.strip_prefix(prefix)
                    .and_then(|suffix| suffix.parse::<u8>().ok())
                    .is_some_and(|number| (1..=9).contains(&number))
            })
        {
            return Err(format!("Unsafe archive path: {name}"));
        }
    }
    Ok(relative)
}

fn extract_archive(
    archive_path: &Path,
    destination_root: &Path,
    budget: &mut ExtractionBudget,
) -> Result<(), String> {
    let file = File::open(archive_path)
        .map_err(|error| format!("Unable to open {}: {error}", archive_path.display()))?;
    let mut archive = ZipArchive::new(file)
        .map_err(|error| format!("Unable to read archive {}: {error}", archive_path.display()))?;
    for index in 0..archive.len() {
        budget.entries += 1;
        if budget.entries > MAX_ARCHIVE_ENTRIES {
            return Err("Archive contains too many entries.".to_string());
        }
        let entry = archive
            .by_index(index)
            .map_err(|error| format!("Unable to read archive entry {index}: {error}"))?;
        if entry.is_symlink() {
            return Err(format!(
                "Archive contains a symbolic link: {}",
                entry.name()
            ));
        }
        let relative = validate_archive_path(entry.name())?;
        let destination = destination_root.join(relative);
        if entry.is_dir() {
            fs::create_dir_all(&destination).map_err(|error| {
                format!(
                    "Unable to create import directory {}: {error}",
                    destination.display()
                )
            })?;
            continue;
        }

        let declared_size = entry.size();
        budget.bytes = budget
            .bytes
            .checked_add(declared_size)
            .ok_or_else(|| "Archive size overflow.".to_string())?;
        if budget.bytes > MAX_ARCHIVE_BYTES {
            return Err("Archive expands beyond the 8 GiB safety limit.".to_string());
        }
        let parent = destination
            .parent()
            .ok_or_else(|| format!("Invalid archive destination: {}", destination.display()))?;
        fs::create_dir_all(parent).map_err(|error| {
            format!(
                "Unable to create import directory {}: {error}",
                parent.display()
            )
        })?;
        let mut output = OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&destination)
            .map_err(|error| {
                format!(
                    "Unable to create extracted file {}: {error}",
                    destination.display()
                )
            })?;
        let copied = io::copy(
            &mut entry.take(declared_size.saturating_add(1)),
            &mut output,
        )
        .map_err(|error| format!("Unable to extract {}: {error}", destination.display()))?;
        if copied != declared_size {
            return Err(format!(
                "Archive entry {} did not match its declared size.",
                destination.display()
            ));
        }
    }
    Ok(())
}

fn collect_files(root: &Path, depth: usize, output: &mut Vec<PathBuf>) -> Result<(), String> {
    if depth > MAX_ARCHIVE_DEPTH {
        return Err("Archive directory nesting is too deep.".to_string());
    }
    for entry in
        fs::read_dir(root).map_err(|error| format!("Unable to read {}: {error}", root.display()))?
    {
        let entry = entry.map_err(|error| format!("Unable to read archive directory: {error}"))?;
        let file_type = entry
            .file_type()
            .map_err(|error| format!("Unable to inspect {}: {error}", entry.path().display()))?;
        if file_type.is_symlink() {
            continue;
        }
        if file_type.is_dir() {
            collect_files(&entry.path(), depth + 1, output)?;
        } else if file_type.is_file() {
            output.push(entry.path());
        }
    }
    Ok(())
}

fn unpack_nested_mcpack_archives(root: &Path, budget: &mut ExtractionBudget) -> Result<(), String> {
    let mut processed = HashSet::new();
    let mut unpacked_count = 0usize;
    loop {
        let mut files = Vec::new();
        collect_files(root, 0, &mut files)?;
        let next = files.into_iter().find(|path| {
            path.extension()
                .and_then(|extension| extension.to_str())
                .is_some_and(|extension| {
                    extension.eq_ignore_ascii_case("mcpack") && !processed.contains(path)
                })
        });
        let Some(archive_path) = next else {
            break;
        };
        processed.insert(archive_path.clone());
        unpacked_count += 1;
        if unpacked_count > MAX_ARCHIVE_ENTRIES {
            return Err("Add-on contains too many nested packs.".to_string());
        }
        let destination = root.join(format!(".aqua-unpacked-{unpacked_count}"));
        fs::create_dir(&destination)
            .map_err(|error| format!("Unable to prepare nested pack extraction: {error}"))?;
        extract_archive(&archive_path, &destination, budget)?;
    }
    Ok(())
}

fn collect_manifest_paths(root: &Path, output: &mut Vec<PathBuf>) -> Result<(), String> {
    let mut files = Vec::new();
    collect_files(root, 0, &mut files)?;
    output.extend(files.into_iter().filter(|path| {
        path.file_name()
            .and_then(|name| name.to_str())
            .is_some_and(|name| name.eq_ignore_ascii_case("manifest.json"))
    }));
    Ok(())
}

fn collect_validated_packs(root: &Path) -> Result<Vec<ValidatedPack>, String> {
    let mut manifests = Vec::new();
    collect_manifest_paths(root, &mut manifests)?;
    manifests.sort();
    if manifests.is_empty() {
        return Err("The archive contains no manifest.json pack.".to_string());
    }

    let mut packs = Vec::new();
    for manifest in manifests {
        packs.push(validate_manifest(&manifest)?);
    }
    Ok(packs)
}

fn validate_embedded_manifests(root: &Path) -> Result<(), String> {
    let mut manifests = Vec::new();
    collect_manifest_paths(root, &mut manifests)?;
    for manifest in manifests {
        validate_manifest(&manifest)?;
    }
    Ok(())
}

fn sanitize_folder_name(name: &str) -> String {
    let cleaned = name
        .chars()
        .filter_map(|character| {
            if character.is_ascii_alphanumeric() {
                Some(character)
            } else if matches!(character, '-' | '_' | ' ') {
                Some('_')
            } else {
                None
            }
        })
        .collect::<String>()
        .trim_matches('_')
        .to_string();
    if cleaned.is_empty() {
        "bedrock-content".to_string()
    } else {
        cleaned
    }
}

fn copy_dir_all(source: &Path, destination: &Path) -> io::Result<()> {
    fs::create_dir(destination)?;
    for entry in fs::read_dir(source)? {
        let entry = entry?;
        let file_type = entry.file_type()?;
        if file_type.is_symlink() {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "symbolic links are not allowed in imported content",
            ));
        }
        let from = entry.path();
        let to = destination.join(entry.file_name());
        if file_type.is_dir() {
            copy_dir_all(&from, &to)?;
        } else if file_type.is_file() {
            fs::copy(&from, &to)?;
        }
    }
    Ok(())
}

fn installed_packs(root: &Path) -> Vec<ValidatedPack> {
    let mut packs = Vec::new();
    for group in ["resource_packs", "behavior_packs", "skin_packs"] {
        let path = root.join(group);
        let Ok(entries) = fs::read_dir(path) else {
            continue;
        };
        for entry in entries.flatten() {
            let manifest = entry.path().join("manifest.json");
            if manifest.exists() {
                if let Ok(pack) = validate_manifest(&manifest) {
                    packs.push(pack);
                }
            }
        }
    }
    packs
}

fn next_pack_destination(root: &Path, pack: &ValidatedPack) -> PathBuf {
    let target_root = root.join(pack.kind.folder_name());
    let base = format!(
        "{}_{}_{}",
        sanitize_folder_name(&pack.name),
        &pack.uuid[..8],
        version_string(&pack.version)
    );
    let mut destination = target_root.join(&base);
    let mut suffix = 2usize;
    while destination.exists() {
        destination = target_root.join(format!("{base}_{suffix}"));
        suffix += 1;
    }
    destination
}

fn unique_staging_path(parent: &Path, stem: &str, index: usize) -> PathBuf {
    parent.join(format!(
        ".aqua-{stem}-{}-{}-{index}",
        std::process::id(),
        Utc::now().timestamp_nanos_opt().unwrap_or_default()
    ))
}

fn install_validated_packs(
    root: &Path,
    packs: Vec<ValidatedPack>,
) -> Result<(usize, usize, Vec<PathBuf>), String> {
    let installed = installed_packs(root);
    let mut planned = Vec::new();
    let mut skipped = 0usize;
    for pack in packs {
        if installed
            .iter()
            .any(|existing| existing.uuid == pack.uuid && existing.version == pack.version)
            || planned
                .iter()
                .any(|(candidate, _): &(ValidatedPack, PathBuf)| {
                    candidate.uuid == pack.uuid && candidate.version == pack.version
                })
        {
            skipped += 1;
            continue;
        }
        let destination = next_pack_destination(root, &pack);
        planned.push((pack, destination));
    }

    for group in ["resource_packs", "behavior_packs", "skin_packs"] {
        fs::create_dir_all(root.join(group))
            .map_err(|error| format!("Unable to create {}: {error}", root.join(group).display()))?;
    }

    let mut staged = Vec::new();
    for (index, (pack, destination)) in planned.iter().enumerate() {
        let parent = destination
            .parent()
            .ok_or_else(|| "Pack destination has no parent folder.".to_string())?;
        let staging = unique_staging_path(parent, "pack", index);
        if let Err(error) = copy_dir_all(&pack.source_dir, &staging) {
            for path in &staged {
                let _ = fs::remove_dir_all(path);
            }
            return Err(format!("Unable to stage pack {}: {error}", pack.name));
        }
        staged.push(staging);
    }

    let mut committed = Vec::new();
    for (index, (_, destination)) in planned.iter().enumerate() {
        if let Err(error) = fs::rename(&staged[index], destination) {
            for path in &committed {
                let _ = fs::remove_dir_all(path);
            }
            for path in &staged[index..] {
                let _ = fs::remove_dir_all(path);
            }
            return Err(format!(
                "Unable to install pack at {}: {error}",
                destination.display()
            ));
        }
        committed.push(destination.clone());
    }

    Ok((committed.len(), skipped, committed))
}

fn find_world_roots(root: &Path) -> Result<Vec<PathBuf>, String> {
    let mut files = Vec::new();
    collect_files(root, 0, &mut files)?;
    let mut candidates = Vec::new();
    for file in files {
        if file
            .file_name()
            .and_then(|name| name.to_str())
            .is_some_and(|name| name.eq_ignore_ascii_case("level.dat"))
        {
            if let Some(parent) = file.parent() {
                if is_valid_world_root(parent) && !candidates.contains(&parent.to_path_buf()) {
                    candidates.push(parent.to_path_buf());
                }
            }
        }
    }
    Ok(candidates)
}

fn is_valid_world_root(root: &Path) -> bool {
    let Ok(data) = fs::read(root.join("level.dat")) else {
        return false;
    };
    if data.len() < 12 || data[8] != 10 {
        return false;
    }
    let payload_length = u32::from_le_bytes([data[4], data[5], data[6], data[7]]) as usize;
    if payload_length < 4 || payload_length > data.len() - 8 {
        return false;
    }
    fs::read_dir(root.join("db"))
        .ok()
        .and_then(|entries| {
            entries
                .filter_map(Result::ok)
                .find(|entry| entry.file_type().is_ok_and(|kind| kind.is_file()))
        })
        .is_some()
}

fn scan_worlds(root: &Path) -> Vec<BedrockWorld> {
    let worlds_root = root.join("minecraftWorlds");
    let Ok(entries) = fs::read_dir(&worlds_root) else {
        return Vec::new();
    };
    let mut worlds = Vec::new();
    for entry in entries.flatten() {
        let path = entry.path();
        if !entry.file_type().is_ok_and(|kind| kind.is_dir()) || !is_valid_world_root(&path) {
            continue;
        }
        let (active_behavior_pack_uuids, behavior_config_error) =
            match read_pack_config(&path.join("world_behavior_packs.json")) {
                Ok(config) => (
                    config
                        .iter()
                        .filter_map(|entry| {
                            entry
                                .get("pack_id")
                                .and_then(Value::as_str)
                                .map(str::to_ascii_lowercase)
                        })
                        .collect(),
                    None,
                ),
                Err(error) => (Vec::new(), Some(error)),
            };
        let name = fs::read_to_string(path.join("levelname.txt"))
            .ok()
            .map(|name| name.trim().to_string())
            .filter(|name| !name.is_empty())
            .unwrap_or_else(|| {
                path.file_name()
                    .unwrap_or_default()
                    .to_string_lossy()
                    .to_string()
            });
        worlds.push(BedrockWorld {
            name,
            path: path.display().to_string(),
            active_behavior_pack_uuids,
            behavior_config_error,
        });
    }
    worlds.sort_by(|left, right| {
        left.name
            .to_ascii_lowercase()
            .cmp(&right.name.to_ascii_lowercase())
    });
    worlds
}

fn unique_content_destination(root: &Path, name: &str) -> PathBuf {
    let stem = sanitize_folder_name(name);
    let mut destination = root.join(format!(
        "{}_{}",
        stem,
        Utc::now().timestamp_nanos_opt().unwrap_or_default()
    ));
    let mut suffix = 2usize;
    while destination.exists() {
        destination = root.join(format!(
            "{}_{}_{}",
            stem,
            Utc::now().timestamp_nanos_opt().unwrap_or_default(),
            suffix
        ));
        suffix += 1;
    }
    destination
}

fn import_world(
    source: &Path,
    archive_root: &Path,
    package_root: &Path,
    is_template: bool,
) -> Result<PathBuf, String> {
    let world_roots = find_world_roots(archive_root)?;
    if world_roots.len() != 1 {
        return Err(format!(
            "Expected one Bedrock world containing level.dat and db/, found {}.",
            world_roots.len()
        ));
    }
    let world_root = &world_roots[0];
    let destination_root = if is_template {
        package_root.join("world_templates")
    } else {
        package_root.join("minecraftWorlds")
    };
    fs::create_dir_all(&destination_root)
        .map_err(|error| format!("Unable to create {}: {error}", destination_root.display()))?;
    let display_name = fs::read_to_string(world_root.join("levelname.txt"))
        .ok()
        .map(|name| name.trim().to_string())
        .filter(|name| !name.is_empty())
        .unwrap_or_else(|| {
            source
                .file_stem()
                .unwrap_or_default()
                .to_string_lossy()
                .to_string()
        });
    let source_dir = if is_template {
        let mut template_metadata = Vec::new();
        let mut files = Vec::new();
        collect_files(archive_root, 0, &mut files)?;
        template_metadata.extend(files.into_iter().filter(|path| {
            path.file_name()
                .and_then(|name| name.to_str())
                .is_some_and(|name| name.eq_ignore_ascii_case("world_template.json"))
        }));
        if template_metadata.len() != 1 {
            return Err(format!(
                "A world template must contain one world_template.json file; found {}.",
                template_metadata.len()
            ));
        }
        let metadata_path = &template_metadata[0];
        let metadata: Value = serde_json::from_slice(
            &fs::read(metadata_path)
                .map_err(|error| format!("Unable to read template metadata: {error}"))?,
        )
        .map_err(|error| format!("Invalid world_template.json: {error}"))?;
        if !metadata.is_object() {
            return Err("world_template.json must contain a JSON object.".to_string());
        }
        let metadata_root = metadata_path
            .parent()
            .ok_or_else(|| "Template metadata has no parent directory.".to_string())?;
        if world_root.starts_with(metadata_root) {
            metadata_root.to_path_buf()
        } else {
            archive_root.to_path_buf()
        }
    } else {
        world_root.clone()
    };
    let destination = unique_content_destination(&destination_root, &display_name);
    let staging = unique_staging_path(&destination_root, "content", 0);
    if let Err(error) = copy_dir_all(&source_dir, &staging) {
        let _ = fs::remove_dir_all(&staging);
        return Err(format!("Unable to stage content: {error}"));
    }
    if let Err(error) = fs::rename(&staging, &destination) {
        let _ = fs::remove_dir_all(&staging);
        return Err(format!(
            "Unable to install content at {}: {error}",
            destination.display()
        ));
    }
    Ok(destination)
}

fn import_content_into_internal(
    source: &Path,
    package_root: &Path,
    check_game_state: bool,
) -> Result<PackImportResult, String> {
    if !source.is_file() {
        return Err(format!("Pack file not found: {}", source.display()));
    }
    let extension = source
        .extension()
        .and_then(|value| value.to_str())
        .map(str::to_ascii_lowercase)
        .ok_or_else(|| "Unsupported Bedrock content file extension.".to_string())?;
    if !matches!(
        extension.as_str(),
        "mcpack" | "mcaddon" | "mcworld" | "mctemplate"
    ) {
        return Err(format!(
            "Unsupported Bedrock content extension: .{extension}"
        ));
    }
    fs::create_dir_all(package_root).map_err(|error| {
        format!(
            "Unable to prepare Bedrock content folder {}: {error}",
            package_root.display()
        )
    })?;

    let stage = std::env::temp_dir().join(format!(
        "aqua-bedrock-import-{}-{}",
        std::process::id(),
        Utc::now().timestamp_nanos_opt().unwrap_or_default()
    ));
    fs::create_dir(&stage)
        .map_err(|error| format!("Unable to create safe import staging folder: {error}"))?;
    let operation = (|| {
        let mut budget = ExtractionBudget::default();
        extract_archive(source, &stage, &mut budget)?;
        if extension == "mcworld" || extension == "mctemplate" {
            validate_embedded_manifests(&stage)?;
            if check_game_state {
                ensure_game_stopped()?;
            }
            let destination =
                import_world(source, &stage, package_root, extension == "mctemplate")?;
            return Ok(PackImportResult {
                ok: true,
                message: format!(
                    "Imported {} to {}.",
                    source.file_name().unwrap_or_default().to_string_lossy(),
                    destination.display()
                ),
                imported_to: Some(destination.display().to_string()),
                backup_path: None,
                imported_count: 1,
                skipped_count: 0,
            });
        }

        if extension == "mcaddon" {
            unpack_nested_mcpack_archives(&stage, &mut budget)?;
        }
        let packs = collect_validated_packs(&stage)?;
        if extension == "mcpack" && packs.len() != 1 {
            return Err(format!(
                "A .mcpack archive must contain exactly one pack manifest; found {}.",
                packs.len()
            ));
        }
        let (imported_count, skipped_count, installed) =
            install_validated_packs(package_root, packs)?;
        let message = if imported_count == 0 {
            format!(
                "All {} pack(s) were already installed at the same UUID and version.",
                skipped_count
            )
        } else if skipped_count == 0 {
            format!("Imported {imported_count} pack(s) into the Bedrock pack library.")
        } else {
            format!(
                "Imported {imported_count} pack(s); skipped {skipped_count} exact duplicate(s)."
            )
        };
        Ok(PackImportResult {
            ok: true,
            message,
            imported_to: installed
                .first()
                .and_then(|path| path.parent())
                .map(|path| path.display().to_string())
                .or_else(|| Some(package_root.display().to_string())),
            backup_path: None,
            imported_count,
            skipped_count,
        })
    })();

    let cleanup = fs::remove_dir_all(&stage);
    match (operation, cleanup) {
        (Ok(result), Ok(())) => Ok(result),
        (Ok(_), Err(error)) => Err(format!(
            "Import succeeded, but staging cleanup failed: {error}"
        )),
        (Err(error), Ok(())) => Err(error),
        (Err(error), Err(cleanup_error)) => Err(format!(
            "{error} Staging cleanup also failed: {cleanup_error}"
        )),
    }
}

#[cfg(test)]
fn import_content_into(source: &Path, package_root: &Path) -> Result<PackImportResult, String> {
    import_content_into_internal(source, package_root, false)
}

fn ensure_game_stopped() -> Result<(), String> {
    if super::get_game_status()?.running {
        return Err(
            "Close Minecraft before changing pack activation, deleting packs, or importing worlds/templates."
                .to_string(),
        );
    }
    Ok(())
}

pub fn import_pack(file_path: String, _backup_existing: bool) -> Result<PackImportResult, String> {
    let package_root = detect_pack_root()
        .ok_or_else(|| "No Bedrock content folder was found on this machine.".to_string())?;
    import_content_into_internal(&PathBuf::from(file_path), &package_root, true)
}

fn atomic_replace_file(target: &Path, contents: &[u8]) -> Result<(), String> {
    let parent = target
        .parent()
        .ok_or_else(|| format!("{} has no parent directory.", target.display()))?;
    let temporary = unique_staging_path(parent, "pack-config", 0).with_extension("json");
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&temporary)
        .map_err(|error| format!("Unable to stage {}: {error}", target.display()))?;
    if let Err(error) = file.write_all(contents).and_then(|_| file.sync_all()) {
        let _ = fs::remove_file(&temporary);
        return Err(format!("Unable to write {}: {error}", target.display()));
    }
    fs::rename(&temporary, target).map_err(|error| {
        let _ = fs::remove_file(&temporary);
        format!("Unable to replace {} safely: {error}", target.display())
    })
}

fn backup_config_file(target: &Path) -> Result<(), String> {
    match fs::symlink_metadata(target) {
        Ok(metadata) if metadata.file_type().is_symlink() || !metadata.is_file() => {
            return Err(format!(
                "{} is not a regular configuration file.",
                target.display()
            ));
        }
        Ok(_) => {
            let contents = fs::read(target).map_err(|error| {
                format!("Unable to read {} for backup: {error}", target.display())
            })?;
            let parent = target
                .parent()
                .ok_or_else(|| format!("{} has no parent directory.", target.display()))?;
            let filename = target.file_name().unwrap_or_default().to_string_lossy();
            for suffix in 0..1000 {
                let backup = parent.join(format!(
                    "{filename}.aqua-backup-{}-{suffix}",
                    Utc::now().timestamp_nanos_opt().unwrap_or_default()
                ));
                match OpenOptions::new()
                    .write(true)
                    .create_new(true)
                    .open(&backup)
                {
                    Ok(mut file) => {
                        file.write_all(&contents)
                            .and_then(|_| file.sync_all())
                            .map_err(|error| {
                                format!("Unable to write backup {}: {error}", backup.display())
                            })?;
                        return Ok(());
                    }
                    Err(error) if error.kind() == io::ErrorKind::AlreadyExists => continue,
                    Err(error) => {
                        return Err(format!(
                            "Unable to create backup {}: {error}",
                            backup.display()
                        ));
                    }
                }
            }
            return Err(format!(
                "Unable to allocate a unique backup name for {}.",
                target.display()
            ));
        }
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        Err(error) => return Err(format!("Unable to inspect {}: {error}", target.display())),
    }
    Ok(())
}

fn atomic_write_pack_config(target: &Path, entries: &[Value]) -> Result<(), String> {
    let contents = serde_json::to_vec_pretty(entries)
        .map_err(|error| format!("Unable to serialize {}: {error}", target.display()))?;
    backup_config_file(target)?;
    atomic_replace_file(target, &contents)
}

fn atomic_write_global_resources(root: &Path, entries: &[Value]) -> Result<(), String> {
    atomic_write_pack_config(&root.join("global_resource_packs.json"), entries)
}

fn resolve_managed_pack(root: &Path, pack_path: &Path) -> Result<(PathBuf, PackKind), String> {
    let metadata = fs::symlink_metadata(pack_path)
        .map_err(|error| format!("Unable to inspect pack {}: {error}", pack_path.display()))?;
    if metadata.file_type().is_symlink() || !metadata.is_dir() {
        return Err("Only installed pack folders can be changed.".to_string());
    }
    let canonical_pack = fs::canonicalize(pack_path)
        .map_err(|error| format!("Unable to resolve pack path: {error}"))?;
    for kind in [PackKind::Resource, PackKind::Behavior, PackKind::Skin] {
        let group = root.join(kind.folder_name());
        if !group.exists() {
            continue;
        }
        let canonical_group = fs::canonicalize(&group)
            .map_err(|error| format!("Unable to resolve pack library: {error}"))?;
        if canonical_pack.parent() == Some(canonical_group.as_path()) {
            return Ok((canonical_pack, kind));
        }
    }
    Err("The selected pack is outside Aqua's Bedrock pack library.".to_string())
}

fn resolve_managed_world(root: &Path, world_path: &Path) -> Result<PathBuf, String> {
    let metadata = fs::symlink_metadata(world_path)
        .map_err(|error| format!("Unable to inspect world {}: {error}", world_path.display()))?;
    if metadata.file_type().is_symlink() || !metadata.is_dir() {
        return Err("Only installed Minecraft worlds can be changed.".to_string());
    }
    let canonical_world = fs::canonicalize(world_path)
        .map_err(|error| format!("Unable to resolve world path: {error}"))?;
    let worlds_root = fs::canonicalize(root.join("minecraftWorlds"))
        .map_err(|error| format!("Unable to resolve the Minecraft world library: {error}"))?;
    if canonical_world.parent() != Some(worlds_root.as_path())
        || !is_valid_world_root(&canonical_world)
    {
        return Err("The selected directory is not a valid installed Minecraft world.".to_string());
    }
    Ok(canonical_world)
}

fn update_pack_config(path: &Path, pack: &ValidatedPack, enabled: bool) -> Result<(), String> {
    let mut entries = read_pack_config(path)?;
    entries.retain(|entry| {
        !entry
            .get("pack_id")
            .and_then(Value::as_str)
            .is_some_and(|id| id.eq_ignore_ascii_case(&pack.uuid))
    });
    if enabled {
        entries.push(json!({
            "pack_id": pack.uuid,
            "version": pack.version,
        }));
    }
    atomic_write_pack_config(path, &entries)
}

fn set_pack_enabled_at_root(
    root: &Path,
    pack_path: &Path,
    enabled: bool,
    world_path: Option<&Path>,
) -> Result<(), String> {
    let (canonical_pack, kind) = resolve_managed_pack(root, pack_path)?;
    let pack = validate_manifest(&canonical_pack.join("manifest.json"))?;
    if pack.kind != kind {
        return Err("The pack manifest type does not match its library folder.".to_string());
    }
    match kind {
        PackKind::Resource => {
            update_pack_config(&root.join("global_resource_packs.json"), &pack, enabled)
        }
        PackKind::Behavior => {
            let world_path = world_path.ok_or_else(|| {
                "Choose a world before enabling or disabling a behavior pack.".to_string()
            })?;
            let world = resolve_managed_world(root, world_path)?;
            update_pack_config(&world.join("world_behavior_packs.json"), &pack, enabled)
        }
        PackKind::Skin => Err("Skin packs cannot be enabled by Aqua.".to_string()),
    }
}

pub fn set_pack_enabled(
    pack_path: String,
    enabled: bool,
    world_path: Option<String>,
) -> Result<(), String> {
    ensure_game_stopped()?;
    let root = detect_pack_root()
        .ok_or_else(|| "No Bedrock content folder was found on this machine.".to_string())?;
    set_pack_enabled_at_root(
        &root,
        &PathBuf::from(pack_path),
        enabled,
        world_path.as_deref().map(Path::new),
    )
}

fn remove_pack_references_from_worlds(root: &Path, uuid: &str) -> Result<(), String> {
    let worlds_root = root.join("minecraftWorlds");
    let Ok(world_entries) = fs::read_dir(&worlds_root) else {
        return Ok(());
    };
    let mut updates = Vec::new();
    for entry in world_entries {
        let entry = entry.map_err(|error| {
            format!(
                "Unable to inspect world library {}: {error}",
                worlds_root.display()
            )
        })?;
        let world_path = entry.path();
        if !entry
            .file_type()
            .map_err(|error| format!("Unable to inspect world {}: {error}", world_path.display()))?
            .is_dir()
            || !is_valid_world_root(&world_path)
        {
            continue;
        }
        let config_path = world_path.join("world_behavior_packs.json");
        let contents = match fs::read(&config_path) {
            Ok(contents) => contents,
            Err(error) if error.kind() == io::ErrorKind::NotFound => continue,
            Err(error) => {
                return Err(format!("Unable to read {}: {error}", config_path.display()));
            }
        };
        let mut entries: Vec<Value> = serde_json::from_slice(&contents)
            .map_err(|error| format!("Invalid {}: {error}", config_path.display()))?;
        let before = entries.len();
        entries.retain(|entry| {
            !entry
                .get("pack_id")
                .and_then(Value::as_str)
                .is_some_and(|id| id.eq_ignore_ascii_case(uuid))
        });
        if entries.len() != before {
            updates.push((config_path, contents, entries));
        }
    }

    let mut committed: Vec<(PathBuf, Vec<u8>)> = Vec::new();
    for (config_path, original, entries) in updates {
        if let Err(error) = atomic_write_pack_config(&config_path, &entries) {
            let rollback_failures = committed
                .iter()
                .filter_map(|(path, contents)| {
                    atomic_replace_file(path, contents)
                        .err()
                        .map(|rollback| format!("{}: {rollback}", path.display()))
                })
                .collect::<Vec<_>>();
            if rollback_failures.is_empty() {
                return Err(error);
            }
            return Err(format!(
                "{error} Some world configuration rollback failed: {}",
                rollback_failures.join("; ")
            ));
        }
        committed.push((config_path, original));
    }
    Ok(())
}

fn remove_pack_at_root(root: &Path, pack_path: &Path) -> Result<(), String> {
    let (canonical_pack, folder_kind) = resolve_managed_pack(root, pack_path)?;
    let manifest = canonical_pack.join("manifest.json");
    let pack = if manifest.exists() {
        validate_manifest(&manifest).ok()
    } else {
        None
    };
    if let Some(pack) = &pack {
        if pack.kind != folder_kind {
            return Err("The pack manifest type does not match its library folder.".to_string());
        }
    }
    let parent = canonical_pack
        .parent()
        .ok_or_else(|| "The selected pack has no parent directory.".to_string())?;
    let staged = unique_staging_path(parent, "deleted-pack", 0);
    fs::rename(&canonical_pack, &staged)
        .map_err(|error| format!("Unable to stage pack removal: {error}"))?;

    let deactivation = (|| match pack {
        Some(pack) => match pack.kind {
            PackKind::Resource => {
                let mut entries = read_global_resource_packs(root)?;
                let previous_len = entries.len();
                entries.retain(|entry| {
                    !entry
                        .get("pack_id")
                        .and_then(Value::as_str)
                        .is_some_and(|id| id.eq_ignore_ascii_case(&pack.uuid))
                });
                if entries.len() != previous_len {
                    atomic_write_global_resources(root, &entries)
                } else {
                    Ok(())
                }
            }
            PackKind::Behavior => remove_pack_references_from_worlds(root, &pack.uuid),
            PackKind::Skin => Ok(()),
        },
        None => Ok(()),
    })();
    if let Err(error) = deactivation {
        return match fs::rename(&staged, &canonical_pack) {
            Ok(()) => Err(error),
            Err(restore_error) => Err(format!(
                "{error} The pack folder could not be restored: {restore_error}"
            )),
        };
    }

    if let Err(error) = fs::remove_dir_all(&staged) {
        let restore = fs::rename(&staged, &canonical_pack);
        return Err(match restore {
            Ok(()) => format!(
                "The pack remains installed but was deactivated; removal failed: {error}"
            ),
            Err(restore_error) => format!(
                "Pack removal failed: {error}. The staged pack could not be restored: {restore_error}"
            ),
        });
    }
    Ok(())
}

pub fn remove_pack(pack_path: String) -> Result<(), String> {
    ensure_game_stopped()?;
    let root = detect_pack_root()
        .ok_or_else(|| "No Bedrock content folder was found on this machine.".to_string())?;
    remove_pack_at_root(&root, &PathBuf::from(pack_path))
}

#[cfg(test)]
mod tests {
    use super::{
        extract_archive, import_content_into, read_global_resource_packs, read_pack_config,
        remove_pack_at_root, set_pack_enabled_at_root, validate_archive_path, ExtractionBudget,
    };
    use std::fs;
    use std::io::Write;
    use std::path::{Path, PathBuf};
    use zip::write::SimpleFileOptions;
    use zip::ZipWriter;

    fn temporary_directory(name: &str) -> PathBuf {
        let path = std::env::temp_dir().join(format!(
            "aqua-packs-test-{}-{}-{}",
            name,
            std::process::id(),
            chrono::Utc::now().timestamp_nanos_opt().unwrap_or_default()
        ));
        fs::create_dir_all(&path).expect("temporary test directory");
        path
    }

    fn create_archive(path: &Path, entries: &[(&str, &[u8])]) {
        let file = fs::File::create(path).expect("archive file");
        let mut archive = ZipWriter::new(file);
        for (name, contents) in entries {
            archive
                .start_file(*name, SimpleFileOptions::default())
                .expect("archive entry");
            archive.write_all(contents).expect("archive content");
        }
        archive.finish().expect("finish archive");
    }

    fn manifest(uuid: &str, version: [u64; 3], module_type: &str) -> Vec<u8> {
        serde_json::to_vec(&serde_json::json!({
            "format_version": 2,
            "header": {
                "name": "Fixture Pack",
                "uuid": uuid,
                "version": version,
                "min_engine_version": [1, 20, 0]
            },
            "modules": [{
                "type": module_type,
                "uuid": "ac1f0123-4567-489a-bcde-123456789abc",
                "version": version
            }]
        }))
        .expect("manifest JSON")
    }

    fn level_dat() -> Vec<u8> {
        vec![10, 0, 0, 0, 4, 0, 0, 0, 10, 0, 0, 0]
    }

    #[test]
    fn rejects_archive_traversal_before_writing_outside_staging() {
        let root = temporary_directory("traversal");
        let archive_path = root.join("bad.mcpack");
        create_archive(&archive_path, &[("../escaped.txt", b"no")]);
        let stage = root.join("stage");
        fs::create_dir(&stage).expect("stage directory");
        let result = extract_archive(&archive_path, &stage, &mut ExtractionBudget::default());
        assert!(result.unwrap_err().contains("Unsafe archive path"));
        assert!(!root.join("escaped.txt").exists());
        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn rejects_windows_archive_paths_and_reserved_device_names() {
        for path in [
            r"..\outside.txt",
            "C:/outside.txt",
            "/outside.txt",
            "folder/NUL.txt",
            "folder/trailing. ",
        ] {
            assert!(
                validate_archive_path(path).is_err(),
                "unsafe archive path should fail: {path}"
            );
        }
    }

    #[test]
    fn imports_resource_and_behavior_packs_by_manifest_and_deduplicates_versions() {
        let root = temporary_directory("packs");
        let content_root = root.join("com.mojang");
        let resource_archive = root.join("resource.mcpack");
        let resource_manifest = manifest(
            "215a190f-d54c-5f6b-9ba7-4a577e961f1c",
            [1, 0, 0],
            "resources",
        );
        create_archive(
            &resource_archive,
            &[
                ("AquaEmotes/manifest.json", &resource_manifest),
                ("AquaEmotes/textures/icon.png", b"icon"),
            ],
        );
        let imported = import_content_into(&resource_archive, &content_root).expect("import");
        assert_eq!(imported.imported_count, 1);
        assert!(content_root.join("resource_packs").exists());
        assert_eq!(
            import_content_into(&resource_archive, &content_root)
                .expect("duplicate import")
                .skipped_count,
            1
        );
        let newer_version = manifest(
            "215a190f-d54c-5f6b-9ba7-4a577e961f1c",
            [2, 0, 0],
            "resources",
        );
        let update_archive = root.join("resource-update.mcpack");
        create_archive(
            &update_archive,
            &[
                ("manifest.json", &newer_version),
                ("textures/icon.png", b"v2"),
            ],
        );
        assert_eq!(
            import_content_into(&update_archive, &content_root)
                .expect("different version import")
                .imported_count,
            1
        );
        assert_eq!(
            fs::read_dir(content_root.join("resource_packs"))
                .expect("resource packs")
                .count(),
            2,
            "different versions of a UUID are retained side-by-side"
        );

        let behavior_archive = root.join("behavior.mcpack");
        let behavior_manifest = manifest("315a190f-d54c-5f6b-9ba7-4a577e961f1c", [1, 0, 0], "data");
        create_archive(
            &behavior_archive,
            &[("manifest.json", &behavior_manifest), ("items.json", b"{}")],
        );
        import_content_into(&behavior_archive, &content_root).expect("behavior import");
        let behavior_root = content_root.join("behavior_packs");
        assert!(behavior_root.exists());
        let behavior_pack = fs::read_dir(&behavior_root)
            .expect("behavior pack library")
            .next()
            .expect("installed behavior pack")
            .expect("behavior pack entry")
            .path();
        let world = content_root.join("minecraftWorlds").join("fixture-world");
        fs::create_dir_all(world.join("db")).expect("world database");
        fs::write(world.join("level.dat"), level_dat()).expect("world level data");
        fs::write(world.join("db/000001.ldb"), b"world-data").expect("world database file");
        fs::write(world.join("levelname.txt"), "Fixture World").expect("world name");
        set_pack_enabled_at_root(&content_root, &behavior_pack, true, Some(&world))
            .expect("enable behavior pack for a world");
        assert_eq!(
            read_pack_config(&world.join("world_behavior_packs.json"))
                .expect("world pack config")
                .len(),
            1
        );
        remove_pack_at_root(&content_root, &behavior_pack)
            .expect("remove behavior pack from library and world config");
        assert!(read_pack_config(&world.join("world_behavior_packs.json"))
            .expect("world pack config")
            .is_empty());
        assert!(!behavior_pack.exists());
        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn imports_both_pack_types_from_nested_mcaddon_files() {
        let root = temporary_directory("addon");
        let content_root = root.join("com.mojang");
        let resource_path = root.join("inner-resource.mcpack");
        let behavior_path = root.join("inner-behavior.mcpack");
        let resource_manifest = manifest(
            "215a190f-d54c-5f6b-9ba7-4a577e961f1c",
            [1, 0, 0],
            "resources",
        );
        let behavior_manifest = manifest("315a190f-d54c-5f6b-9ba7-4a577e961f1c", [1, 0, 0], "data");
        create_archive(
            &resource_path,
            &[
                ("manifest.json", &resource_manifest),
                ("textures/a.png", b"r"),
            ],
        );
        create_archive(
            &behavior_path,
            &[
                ("manifest.json", &behavior_manifest),
                ("entities/a.json", b"{}"),
            ],
        );
        let resource_bytes = fs::read(resource_path).expect("resource pack bytes");
        let behavior_bytes = fs::read(behavior_path).expect("behavior pack bytes");
        let addon_path = root.join("combined.mcaddon");
        create_archive(
            &addon_path,
            &[
                ("resource/pack.mcpack", &resource_bytes),
                ("behavior/pack.mcpack", &behavior_bytes),
            ],
        );

        let result = import_content_into(&addon_path, &content_root).expect("addon import");
        assert_eq!(result.imported_count, 2);
        assert!(content_root.join("resource_packs").exists());
        assert!(content_root.join("behavior_packs").exists());
        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn global_resource_pack_toggle_preserves_other_entries_and_deletes_activation() {
        let root = temporary_directory("activation");
        let pack_dir = root.join("resource_packs").join("resource");
        fs::create_dir_all(&pack_dir).expect("pack folder");
        fs::write(
            pack_dir.join("manifest.json"),
            manifest(
                "215a190f-d54c-5f6b-9ba7-4a577e961f1c",
                [1, 0, 0],
                "resources",
            ),
        )
        .expect("manifest");
        let other =
            serde_json::json!({"pack_id":"315a190f-d54c-5f6b-9ba7-4a577e961f1c","version":[2,0,0]});
        fs::write(
            root.join("global_resource_packs.json"),
            serde_json::to_vec(&vec![other.clone()]).expect("config"),
        )
        .expect("config file");

        set_pack_enabled_at_root(&root, &pack_dir, true, None).expect("enable");
        let enabled = read_global_resource_packs(&root).expect("read enabled config");
        assert_eq!(enabled.len(), 2);
        set_pack_enabled_at_root(&root, &pack_dir, false, None).expect("disable");
        let disabled = read_global_resource_packs(&root).expect("read disabled config");
        assert_eq!(disabled, vec![other]);
        remove_pack_at_root(&root, &pack_dir).expect("remove pack");
        assert!(!pack_dir.exists());
        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn rejects_invalid_manifest_and_non_pack_world_content_is_not_misclassified() {
        let root = temporary_directory("invalid");
        let content_root = root.join("com.mojang");
        let archive = root.join("bad.mcpack");
        create_archive(&archive, &[("manifest.json", br#"{"header":{}}"#)]);
        assert!(import_content_into(&archive, &content_root)
            .unwrap_err()
            .contains("missing or invalid UUID"));
        assert!(!content_root.join("resource_packs").exists());
        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn imports_mcworld_to_minecraft_worlds_and_templates_to_template_library() {
        let root = temporary_directory("worlds");
        let content_root = root.join("com.mojang");
        let world_archive = root.join("sample.mcworld");
        create_archive(
            &world_archive,
            &[
                ("level.dat", &level_dat()),
                ("levelname.txt", b"Aqua Test World"),
                ("db/000001.ldb", b"world-data"),
            ],
        );
        let result = import_content_into(&world_archive, &content_root).expect("world import");
        assert_eq!(result.imported_count, 1);
        assert!(content_root.join("minecraftWorlds").exists());

        let template_archive = root.join("sample.mctemplate");
        create_archive(
            &template_archive,
            &[
                ("world_template.json", br#"{"version":"1.0.0"}"#),
                ("level.dat", &level_dat()),
                ("db/000001.ldb", b"world-data"),
            ],
        );
        let result =
            import_content_into(&template_archive, &content_root).expect("template import");
        assert_eq!(result.imported_count, 1);
        assert!(content_root.join("world_templates").exists());
        let _ = fs::remove_dir_all(root);
    }

    #[cfg(target_os = "windows")]
    #[test]
    fn world_import_is_blocked_when_minecraft_is_running() {
        if super::super::get_game_status()
            .expect("Minecraft process state")
            .running
        {
            let root = temporary_directory("running-game");
            let archive = root.join("world.mcworld");
            create_archive(
                &archive,
                &[
                    ("level.dat", &level_dat()),
                    ("db/000001.ldb", b"world-data"),
                ],
            );
            let error =
                super::import_content_into_internal(&archive, &root.join("com.mojang"), true)
                    .expect_err("running Minecraft must block world import");
            assert!(error.contains("Close Minecraft"));
            assert!(!root.join("com.mojang/minecraftWorlds").exists());
            let _ = fs::remove_dir_all(root);
        }
    }
}
