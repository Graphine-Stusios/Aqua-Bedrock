use serde::{Deserialize, Serialize};
use serde_json::{json, Map, Value};
use std::collections::{BTreeMap, HashSet};
use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

const PNG_SIGNATURE: &[u8] = b"\x89PNG\r\n\x1a\n";
const MAX_PARTS: usize = 64;
const MAX_KEYS_PER_CHANNEL: usize = 100_000;
const MAX_TICK: i32 = 20_000;

#[derive(Clone, Debug)]
struct Keyframe {
    tick: i32,
    value: f64,
    ease: u8,
}

#[derive(Clone, Debug)]
struct Bone {
    name: String,
    channels: [Vec<Keyframe>; 8],
}

#[derive(Clone, Debug)]
struct ParsedEmote {
    id: String,
    display_name: String,
    description: String,
    author: String,
    looped: bool,
    return_tick: i32,
    end_tick: i32,
    bones: Vec<Bone>,
    icon: Vec<u8>,
}

#[derive(Clone, Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct EmoteManifestEntry {
    pub id: String,
    pub display_name: String,
    pub author: String,
    pub icon: String,
    pub looped: bool,
    pub length: f64,
    pub free: bool,
    pub price: Option<f64>,
    pub description: String,
}

#[derive(Clone, Debug, Serialize)]
pub struct ConversionFailure {
    pub file: String,
    pub error: String,
}

#[derive(Clone, Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ConversionReport {
    pub converted: usize,
    pub failed: Vec<ConversionFailure>,
    pub free_emote_id: Option<String>,
    pub pack_file: Option<String>,
    pub imported_to: Option<String>,
    pub warnings: Vec<String>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
struct ConversionConfig {
    free_emote_id: Option<String>,
    #[serde(default = "default_rotation_signs")]
    rotation_signs: [f64; 3],
    #[serde(default = "default_position_signs")]
    position_signs: [f64; 3],
    #[serde(default = "default_scale")]
    scale: f64,
}

impl Default for ConversionConfig {
    fn default() -> Self {
        Self {
            free_emote_id: None,
            rotation_signs: default_rotation_signs(),
            position_signs: default_position_signs(),
            scale: 1.0,
        }
    }
}

fn default_rotation_signs() -> [f64; 3] {
    [1.0, 1.0, -1.0]
}

fn default_position_signs() -> [f64; 3] {
    [1.0, -1.0, 1.0]
}

fn default_scale() -> f64 {
    1.0
}

#[derive(Debug, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
struct LocalEntitlements {
    #[serde(default)]
    owned_emote_ids: Vec<String>,
}

pub trait EntitlementProvider {
    fn owned_emote_ids(&self) -> HashSet<String>;
    fn is_owned(&self, id: &str) -> bool;
}

pub struct LocalJsonEntitlementProvider {
    owned: HashSet<String>,
}

impl LocalJsonEntitlementProvider {
    pub fn load(path: &Path) -> Result<Self, String> {
        let owned = if path.exists() {
            let bytes = fs::read(path)
                .map_err(|error| format!("Unable to read {}: {error}", path.display()))?;
            serde_json::from_slice::<LocalEntitlements>(&bytes)
                .map_err(|error| format!("Invalid entitlement file {}: {error}", path.display()))?
                .owned_emote_ids
                .into_iter()
                .collect()
        } else {
            HashSet::new()
        };
        Ok(Self { owned })
    }
}

impl EntitlementProvider for LocalJsonEntitlementProvider {
    fn owned_emote_ids(&self) -> HashSet<String> {
        self.owned.clone()
    }

    fn is_owned(&self, id: &str) -> bool {
        self.owned.contains(id)
    }
}

struct Reader<'a> {
    bytes: &'a [u8],
    offset: usize,
}

impl<'a> Reader<'a> {
    fn new(bytes: &'a [u8], offset: usize) -> Self {
        Self { bytes, offset }
    }

    fn take(&mut self, length: usize) -> Result<&'a [u8], String> {
        let end = self
            .offset
            .checked_add(length)
            .ok_or_else(|| "Binary offset overflow.".to_string())?;
        let value = self
            .bytes
            .get(self.offset..end)
            .ok_or_else(|| format!("Unexpected end of file at byte {}.", self.offset))?;
        self.offset = end;
        Ok(value)
    }

    fn u8(&mut self) -> Result<u8, String> {
        Ok(self.take(1)?[0])
    }

    fn i32(&mut self) -> Result<i32, String> {
        Ok(i32::from_be_bytes(
            self.take(4)?.try_into().expect("four bytes"),
        ))
    }

    fn f32(&mut self) -> Result<f32, String> {
        Ok(f32::from_be_bytes(
            self.take(4)?.try_into().expect("four bytes"),
        ))
    }
}

fn clean_format_codes(value: &str) -> String {
    let mut output = String::with_capacity(value.len());
    let mut chars = value.chars();
    while let Some(ch) = chars.next() {
        if ch == '§' {
            let _ = chars.next();
        } else {
            output.push(ch);
        }
    }
    output.trim().to_string()
}

fn component_text(value: &Value) -> Option<String> {
    value
        .as_str()
        .or_else(|| value.get("fallback").and_then(Value::as_str))
        .map(clean_format_codes)
}

fn read_length_prefixed_json(reader: &mut Reader<'_>) -> Result<Value, String> {
    let length = reader.i32()?;
    if !(0..=1_048_576).contains(&length) {
        return Err(format!("Invalid metadata length {length}."));
    }
    let bytes = reader.take(length as usize)?;
    serde_json::from_slice(bytes).map_err(|error| format!("Invalid text component: {error}"))
}

fn valid_ease(ease: u8) -> bool {
    ease == 0 || ease == 1 || (6..=29).contains(&ease)
}

fn find_metadata(bytes: &[u8], start: usize) -> Result<(String, String, String, usize), String> {
    let png = bytes
        .windows(PNG_SIGNATURE.len())
        .position(|window| window == PNG_SIGNATURE)
        .ok_or_else(|| "Embedded PNG icon is missing.".to_string())?;
    let limit = png.min(start.saturating_add(4096));
    for candidate in start..limit {
        let mut reader = Reader::new(bytes, candidate);
        let Ok(name) = read_length_prefixed_json(&mut reader) else {
            continue;
        };
        let Ok(description) = read_length_prefixed_json(&mut reader) else {
            continue;
        };
        let Ok(author_length) = reader.i32() else {
            continue;
        };
        if !(0..=4096).contains(&author_length) {
            continue;
        }
        let Ok(author_bytes) = reader.take(author_length as usize) else {
            continue;
        };
        let Ok(author_raw) = std::str::from_utf8(author_bytes) else {
            continue;
        };
        let author =
            serde_json::from_str::<String>(author_raw).unwrap_or_else(|_| author_raw.to_string());
        let (Some(name), Some(description)) = (component_text(&name), component_text(&description))
        else {
            continue;
        };
        if name.is_empty() {
            continue;
        }
        return Ok((name, description, clean_format_codes(&author), png));
    }
    Err("Could not locate valid name, description, author, and PNG metadata.".to_string())
}

fn emote_id(stem: &str) -> String {
    let mut result = String::new();
    let mut previous_separator = false;
    for ch in stem.chars() {
        if ch.is_ascii_alphanumeric() {
            result.push(ch.to_ascii_lowercase());
            previous_separator = false;
        } else if !previous_separator && !result.is_empty() {
            result.push('-');
            previous_separator = true;
        }
    }
    while result.ends_with('-') {
        result.pop();
    }
    if result.is_empty() {
        "emote".to_string()
    } else {
        result
    }
}

struct AnimationPacket<'a> {
    format_id: u8,
    format_version: u8,
    payload: &'a [u8],
    file_offset: usize,
}

fn find_animation_packet(bytes: &[u8]) -> Result<AnimationPacket<'_>, String> {
    if bytes.len() < 6 {
        return Err("File is shorter than an Emotecraft packet header.".to_string());
    }
    let packet_version = i32::from_be_bytes(bytes[0..4].try_into().expect("four bytes"));
    if packet_version != 8 {
        return Err(format!(
            "Unsupported Emotecraft packet version {packet_version}; expected 8."
        ));
    }
    let mut reader = Reader::new(bytes, 4);
    if reader.u8()? != 0x10 {
        return Err("Emotecraft file packet purpose is not FILE (0x10).".to_string());
    }
    let packet_count = reader.u8()? as usize;
    if packet_count == 0 || packet_count > 64 {
        return Err(format!(
            "Invalid Emotecraft sub-packet count {packet_count}."
        ));
    }
    let mut animation = None;
    for _ in 0..packet_count {
        let format_id = reader.u8()?;
        let format_version = reader.u8()?;
        let size = reader.i32()?;
        if !(0..=16_777_216).contains(&size) {
            return Err(format!("Invalid Emotecraft sub-packet size {size}."));
        }
        let file_offset = reader.offset;
        let payload = reader.take(size as usize)?;
        if format_id == 0 || format_id == 0x99 {
            if animation.is_some() {
                return Err("Emotecraft file contains multiple animation sub-packets.".to_string());
            }
            animation = Some(AnimationPacket {
                format_id,
                format_version,
                payload,
                file_offset,
            });
        }
    }
    animation.ok_or_else(|| {
        "Emotecraft file contains no supported animation sub-packet (legacy 0x00 or modern 0x99)."
            .to_string()
    })
}

fn read_legacy_v1_channels(payload: &[u8]) -> Result<(Vec<Bone>, bool, i32, i32, usize), String> {
    let mut reader = Reader::new(payload, 4);
    let begin_tick = reader.i32()?;
    let declared_end_tick = reader.i32()?;
    let _stop_tick = reader.i32()?;
    let looped = reader.u8()? != 0;
    let return_tick = reader.i32()?.saturating_sub(1).max(0);
    let _flags_and_keyframe_size = reader.take(3)?;

    if begin_tick < 0 || declared_end_tick < begin_tick || declared_end_tick > MAX_TICK {
        return Err(format!(
            "Invalid legacy animation tick range {begin_tick}..{declared_end_tick}."
        ));
    }
    let mut end_tick = declared_end_tick;
    let mut bones = Vec::with_capacity(6);
    for (name, channel_count) in [
        ("head", 6usize),
        ("body", 8),
        ("rightArm", 8),
        ("leftArm", 8),
        ("rightLeg", 8),
        ("leftLeg", 8),
    ] {
        let mut channels: [Vec<Keyframe>; 8] = std::array::from_fn(|_| Vec::new());
        for channel_index in 0..channel_count {
            let count = reader.i32()?;
            if count < 0 {
                continue;
            }
            if count as usize > MAX_KEYS_PER_CHANNEL {
                return Err(format!("Invalid keyframe count {count} in bone {name}."));
            }
            for _ in 0..count {
                let tick = reader.i32()?;
                let value = reader.f32()?;
                let ease = reader.u8()?;
                if tick < 0 || tick > MAX_TICK || !value.is_finite() {
                    return Err(format!("Invalid legacy keyframe in bone {name}."));
                }
                if !valid_ease(ease) {
                    return Err(format!(
                        "Unknown easing id {ease} in legacy bone {name}; conversion stopped for this file."
                    ));
                }
                end_tick = end_tick.max(tick);
                if channel_index < 6 {
                    channels[channel_index].push(Keyframe {
                        tick,
                        value: value as f64,
                        ease,
                    });
                }
            }
        }
        bones.push(Bone {
            name: name.to_string(),
            channels,
        });
    }
    if end_tick == 0 {
        return Err("Legacy animation has no non-zero keyframe ticks.".to_string());
    }
    Ok((bones, looped, return_tick, end_tick, reader.offset))
}

fn parse_emotecraft(bytes: &[u8], source_name: &str) -> Result<ParsedEmote, String> {
    let packet = find_animation_packet(bytes)?;
    let (bones, looped, return_tick, end_tick, animation_end) = if packet.format_id == 0
        && packet.format_version == 1
    {
        read_legacy_v1_channels(packet.payload)?
    } else if packet.format_id == 0 && packet.format_version == 2 {
        let mut reader = Reader::new(packet.payload, 16);
        let looped = reader.u8()? != 0;
        let return_tick = reader.i32()?.saturating_sub(1).max(0);
        let _unknown = reader.take(3)?;
        let part_count = reader.i32()?;
        if !(1..=MAX_PARTS as i32).contains(&part_count) {
            return Err(format!("Invalid part count {part_count}."));
        }
        let mut bones = Vec::with_capacity(part_count as usize);
        let mut end_tick = 0;
        for _ in 0..part_count {
            let name_length = reader.i32()?;
            if !(1..=128).contains(&name_length) {
                return Err(format!("Invalid bone name length {name_length}."));
            }
            let name = std::str::from_utf8(reader.take(name_length as usize)?)
                .map_err(|error| format!("Invalid bone name: {error}"))?
                .to_string();
            let channel_count = if name == "head" || name.ends_with("Item") {
                6
            } else {
                8
            };
            let mut channels: [Vec<Keyframe>; 8] = std::array::from_fn(|_| Vec::new());
            for channel in channels.iter_mut().take(channel_count) {
                let _flag = reader.u8()?;
                let count = reader.i32()?;
                if count == 0 || count == -1 {
                    continue;
                }
                if !(1..=MAX_KEYS_PER_CHANNEL as i32).contains(&count) {
                    return Err(format!("Invalid keyframe count {count} in bone {name}."));
                }
                channel.reserve(count as usize);
                for _ in 0..count {
                    let tick = reader.i32()?;
                    let value = reader.f32()?;
                    let ease = reader.u8()?;
                    if tick < 0 || tick > MAX_TICK || !value.is_finite() {
                        return Err(format!("Invalid keyframe in bone {name}."));
                    }
                    if !valid_ease(ease) {
                        return Err(format!(
                                "Unknown easing id {ease} in bone {name}; conversion stopped for this file."
                            ));
                    }
                    end_tick = end_tick.max(tick);
                    channel.push(Keyframe {
                        tick,
                        value: value as f64,
                        ease,
                    });
                }
            }
            bones.push(Bone { name, channels });
        }
        (bones, looped, return_tick, end_tick, reader.offset)
    } else if packet.format_id == 0x99 {
        return Err(format!(
                "Modern animation sub-packet 0x99 version {} requires expression/varint decoding; this converter currently supports legacy sub-packets 0x00 versions 1 and 2.",
                packet.format_version
            ));
    } else {
        return Err(format!(
            "Unsupported legacy animation sub-packet version {}.",
            packet.format_version
        ));
    };
    if animation_end > packet.payload.len() {
        return Err("Animation keyframe data exceeds its declared packet size.".to_string());
    }

    let (display_name, description, author, png_offset) =
        find_metadata(bytes, packet.file_offset + packet.payload.len())?;
    if bytes.len() - png_offset < PNG_SIGNATURE.len() + 16 {
        return Err("Embedded PNG icon is truncated.".to_string());
    }
    let stem = Path::new(source_name)
        .file_stem()
        .and_then(|value| value.to_str())
        .unwrap_or("emote");
    Ok(ParsedEmote {
        id: emote_id(stem),
        display_name,
        description,
        author,
        looped,
        return_tick: return_tick.clamp(0, end_tick),
        end_tick,
        bones,
        icon: bytes[png_offset..].to_vec(),
    })
}

fn ease_in(family: u8, t: f64) -> f64 {
    match family {
        0 => 1.0 - (t * std::f64::consts::FRAC_PI_2).cos(),
        1 => t.powi(3),
        2 => t.powi(2),
        3 => t.powi(4),
        4 => t.powi(5),
        5 if t == 0.0 => 0.0,
        5 => 2.0_f64.powf(10.0 * t - 10.0),
        6 => 1.0 - (1.0 - t * t).sqrt(),
        _ => {
            let c1 = 1.70158;
            let c3 = c1 + 1.0;
            c3 * t.powi(3) - c1 * t.powi(2)
        }
    }
}

fn ease_out(family: u8, t: f64) -> f64 {
    match family {
        0 => (t * std::f64::consts::FRAC_PI_2).sin(),
        1 => 1.0 - (1.0 - t).powi(3),
        2 => 1.0 - (1.0 - t).powi(2),
        3 => 1.0 - (1.0 - t).powi(4),
        4 => 1.0 - (1.0 - t).powi(5),
        5 if t == 1.0 => 1.0,
        5 => 1.0 - 2.0_f64.powf(-10.0 * t),
        6 => (1.0 - (t - 1.0).powi(2)).sqrt(),
        _ => {
            let c1 = 1.70158;
            let c3 = c1 + 1.0;
            1.0 + c3 * (t - 1.0).powi(3) + c1 * (t - 1.0).powi(2)
        }
    }
}

fn easing(ease: u8, t: f64) -> f64 {
    let t = t.clamp(0.0, 1.0);
    if ease == 0 {
        return t;
    }
    if ease == 1 {
        return 0.0;
    }
    let family = (ease - 6) / 3;
    match (ease - 6) % 3 {
        0 => ease_in(family, t),
        1 => ease_out(family, t),
        _ if t < 0.5 => ease_in(family, t * 2.0) * 0.5,
        _ => 0.5 + ease_out(family, t * 2.0 - 1.0) * 0.5,
    }
}

fn sample_channel(keys: &[Keyframe], tick: i32) -> f64 {
    let Some(first) = keys.first() else {
        return 0.0;
    };
    if tick <= first.tick {
        return first.value;
    }
    for pair in keys.windows(2) {
        let (start, end) = (&pair[0], &pair[1]);
        if tick <= end.tick {
            if end.tick == start.tick {
                return end.value;
            }
            let t = (tick - start.tick) as f64 / (end.tick - start.tick) as f64;
            let adjusted = easing(start.ease, t);
            return start.value + (end.value - start.value) * adjusted;
        }
    }
    keys.last().map(|key| key.value).unwrap_or(0.0)
}

fn sample_ticks(emote: &ParsedEmote) -> Vec<i32> {
    let mut ticks = BTreeMap::new();
    for bone in &emote.bones {
        for channel in &bone.channels {
            for key in channel {
                ticks.insert(key.tick, ());
            }
        }
    }
    let nonlinear = emote
        .bones
        .iter()
        .flat_map(|bone| bone.channels.iter().flatten())
        .any(|key| key.ease != 0);
    if nonlinear {
        (0..=emote.end_tick).collect()
    } else {
        ticks.into_keys().collect()
    }
}

fn bone_vector(bone: &Bone, tick: i32, config: &ConversionConfig, range_start: i32) -> [f64; 6] {
    let mut values = [0.0; 6];
    for axis in 0..3 {
        values[axis] = sample_channel(&bone.channels[axis], tick + range_start)
            * config.position_signs[axis]
            * config.scale;
        values[axis + 3] = sample_channel(&bone.channels[axis + 3], tick + range_start)
            * config.rotation_signs[axis]
            * 180.0
            / std::f64::consts::PI;
    }
    values
}

fn animation_value(
    emote: &ParsedEmote,
    config: &ConversionConfig,
    start_tick: i32,
    end_tick: i32,
    looping: bool,
) -> Value {
    let sampled_ticks = sample_ticks(emote);
    let ticks: Vec<i32> = sampled_ticks
        .into_iter()
        .filter(|tick| *tick >= start_tick && *tick <= end_tick)
        .map(|tick| tick - start_tick)
        .collect();
    let mut bones = Map::new();
    for bone in &emote.bones {
        let mut position = Map::new();
        let mut rotation = Map::new();
        for tick in &ticks {
            let vector = bone_vector(bone, *tick, config, start_tick);
            let time = format!("{:.3}", *tick as f64 / 20.0);
            position.insert(time.clone(), json!([vector[0], vector[1], vector[2]]));
            rotation.insert(time, json!([vector[3], vector[4], vector[5]]));
        }
        let mut bone_value = Map::new();
        if bone.channels[..3].iter().any(|channel| !channel.is_empty()) {
            bone_value.insert("position".to_string(), Value::Object(position));
        }
        if bone.channels[3..6]
            .iter()
            .any(|channel| !channel.is_empty())
        {
            bone_value.insert("rotation".to_string(), Value::Object(rotation));
        }
        if !bone_value.is_empty() {
            bones.insert(bone.name.clone(), Value::Object(bone_value));
        }
    }
    json!({
        "loop": looping,
        "animation_length": (end_tick - start_tick) as f64 / 20.0,
        "bones": bones
    })
}

fn write_json(path: &Path, value: &Value) -> Result<(), String> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)
            .map_err(|error| format!("Unable to create {}: {error}", parent.display()))?;
    }
    let bytes = serde_json::to_vec_pretty(value)
        .map_err(|error| format!("Unable to serialize {}: {error}", path.display()))?;
    fs::write(path, bytes).map_err(|error| format!("Unable to write {}: {error}", path.display()))
}

fn read_conversion_config(path: &Path) -> Result<ConversionConfig, String> {
    if !path.exists() {
        let config = ConversionConfig::default();
        write_json(
            path,
            &serde_json::to_value(&config).map_err(|error| error.to_string())?,
        )?;
        return Ok(config);
    }
    let bytes = fs::read(path).map_err(|error| {
        format!(
            "Unable to read conversion config {}: {error}",
            path.display()
        )
    })?;
    let config: ConversionConfig = serde_json::from_slice(&bytes)
        .map_err(|error| format!("Invalid conversion config {}: {error}", path.display()))?;
    if config
        .rotation_signs
        .iter()
        .chain(config.position_signs.iter())
        .any(|value| !value.is_finite() || value.abs() > 4.0)
        || !config.scale.is_finite()
        || !(0.1..=4.0).contains(&config.scale)
    {
        return Err("Conversion signs must be finite and scale must be between 0.1 and 4.".into());
    }
    Ok(config)
}

fn convert_one(
    path: &Path,
    output: &Path,
    config: &ConversionConfig,
) -> Result<(ParsedEmote, EmoteManifestEntry), String> {
    let bytes =
        fs::read(path).map_err(|error| format!("Unable to read {}: {error}", path.display()))?;
    let emote = parse_emotecraft(
        &bytes,
        path.file_name()
            .and_then(|name| name.to_str())
            .unwrap_or("emote"),
    )?;
    let split_loop = emote.looped && emote.return_tick > 0 && emote.return_tick < emote.end_tick;
    let animations = if split_loop {
        json!({
            format!("animation.aqua.{}.start", emote.id): animation_value(&emote, config, 0, emote.end_tick, false),
            format!("animation.aqua.{}.loop", emote.id): animation_value(&emote, config, emote.return_tick, emote.end_tick, true)
        })
    } else {
        json!({
            format!("animation.aqua.{}", emote.id): animation_value(&emote, config, 0, emote.end_tick, emote.looped)
        })
    };
    let animation_path = output
        .join("animations")
        .join(format!("{}.animation.json", emote.id));
    write_json(
        &animation_path,
        &json!({"format_version":"1.8.0","animations":animations}),
    )?;
    if split_loop {
        let controller = json!({
            "format_version":"1.10.0",
            "animation_controllers": {
                format!("controller.animation.aqua.{}", emote.id): {
                    "initial_state":"start",
                    "states": {
                        "start": {
                            "animations":[format!("animation.aqua.{}.start", emote.id)],
                            "transitions":[{"loop":"query.all_animations_finished"}]
                        },
                        "loop":{
                            "animations":[format!("animation.aqua.{}.loop", emote.id)],
                            "transitions":[{"exit":"query.all_animations_finished"}]
                        },
                        "exit":{}
                    }
                }
            }
        });
        write_json(
            &output
                .join("animation_controllers")
                .join(format!("{}.controller.json", emote.id)),
            &controller,
        )?;
    }
    let icon_path = format!("textures/emotes/{}.png", emote.id);
    let icon_output = output.join(&icon_path);
    if let Some(parent) = icon_output.parent() {
        fs::create_dir_all(parent)
            .map_err(|error| format!("Unable to create {}: {error}", parent.display()))?;
    }
    fs::write(&icon_output, &emote.icon)
        .map_err(|error| format!("Unable to write {}: {error}", icon_output.display()))?;
    let entry = EmoteManifestEntry {
        id: emote.id.clone(),
        display_name: emote.display_name.clone(),
        author: emote.author.clone(),
        icon: icon_path,
        looped: emote.looped,
        length: emote.end_tick as f64 / 20.0,
        free: false,
        price: None,
        description: emote.description.clone(),
    };
    Ok((emote, entry))
}

fn sanitized_field(value: &str) -> String {
    value.replace(['\t', '\r', '\n'], " ")
}

fn write_wheel_catalog(
    path: &Path,
    emotes: &[(ParsedEmote, EmoteManifestEntry)],
    owned: &HashSet<String>,
    free_id: Option<&str>,
    config: &ConversionConfig,
) -> Result<(), String> {
    let mut file = File::create(path)
        .map_err(|error| format!("Unable to create {}: {error}", path.display()))?;
    writeln!(file, "AQUA_EMOTE_WHEEL\t1")
        .map_err(|error| format!("Unable to write {}: {error}", path.display()))?;
    for (emote, entry) in emotes {
        if !owned.contains(&emote.id) && free_id != Some(emote.id.as_str()) {
            continue;
        }
        writeln!(
            file,
            "E\t{}\t{}\t{}\t{}\t{:.3}\t{}",
            entry.id,
            sanitized_field(&entry.display_name),
            sanitized_field(&entry.author),
            u8::from(entry.looped),
            entry.length,
            entry.icon
        )
        .map_err(|error| format!("Unable to write {}: {error}", path.display()))?;
        for tick in 0..=emote.end_tick {
            for bone in &emote.bones {
                let vector = bone_vector(bone, tick, config, 0);
                writeln!(
                    file,
                    "K\t{}\t{}\t{}\t{:.5}\t{:.5}\t{:.5}\t{:.5}\t{:.5}\t{:.5}",
                    emote.id,
                    tick,
                    bone.name,
                    vector[0],
                    vector[1],
                    vector[2],
                    vector[3],
                    vector[4],
                    vector[5]
                )
                .map_err(|error| format!("Unable to write {}: {error}", path.display()))?;
            }
        }
    }
    file.flush()
        .map_err(|error| format!("Unable to flush {}: {error}", path.display()))
}

pub fn convert_directory(
    input: &Path,
    output: &Path,
    entitlement_path: &Path,
    config_path: &Path,
) -> Result<ConversionReport, String> {
    if !input.is_dir() {
        return Err(format!(
            "Emote source folder not found: {}",
            input.display()
        ));
    }
    fs::create_dir_all(output)
        .map_err(|error| format!("Unable to create {}: {error}", output.display()))?;
    let mut paths = fs::read_dir(input)
        .map_err(|error| format!("Unable to read {}: {error}", input.display()))?
        .filter_map(Result::ok)
        .map(|entry| entry.path())
        .filter(|path| {
            path.is_file()
                && path
                    .extension()
                    .and_then(|extension| extension.to_str())
                    .is_some_and(|extension| extension.eq_ignore_ascii_case("emotecraft"))
        })
        .collect::<Vec<_>>();
    paths.sort_by_key(|path| {
        path.file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .to_lowercase()
    });
    if paths.is_empty() {
        return Err(format!(
            "No .emotecraft files found in {}.",
            input.display()
        ));
    }

    let config = read_conversion_config(config_path)?;
    let provider = LocalJsonEntitlementProvider::load(entitlement_path)?;
    let mut entries = Vec::new();
    let mut failures = Vec::new();
    let mut ids = HashSet::new();
    for path in paths {
        match convert_one(&path, output, &config) {
            Ok((emote, entry)) => {
                if !ids.insert(emote.id.clone()) {
                    failures.push(ConversionFailure {
                        file: path
                            .file_name()
                            .unwrap_or_default()
                            .to_string_lossy()
                            .to_string(),
                        error: format!("Duplicate emote id {}.", emote.id),
                    });
                    continue;
                }
                entries.push((emote, entry));
            }
            Err(error) => failures.push(ConversionFailure {
                file: path
                    .file_name()
                    .unwrap_or_default()
                    .to_string_lossy()
                    .to_string(),
                error,
            }),
        }
    }

    entries.sort_by(|left, right| {
        left.1
            .display_name
            .to_lowercase()
            .cmp(&right.1.display_name.to_lowercase())
    });
    let free_id = config
        .free_emote_id
        .as_deref()
        .filter(|id| entries.iter().any(|(emote, _)| emote.id == *id))
        .map(str::to_string)
        .or_else(|| entries.first().map(|(emote, _)| emote.id.clone()));
    for (_, entry) in &mut entries {
        entry.free = free_id.as_deref() == Some(entry.id.as_str());
        entry.price = if entry.free { Some(0.0) } else { None };
    }

    let mut owned = provider.owned_emote_ids();
    owned.extend(entries.iter().map(|(emote, _)| emote.id.clone()));
    if let Some(free_id) = &free_id {
        owned.insert(free_id.clone());
    }
    let manifest = json!({
        "formatVersion": 1,
        "freeEmoteId": free_id,
        "emotes": entries.iter().map(|(_, entry)| entry).collect::<Vec<_>>()
    });
    write_json(&output.join("emotes-manifest.json"), &manifest)?;
    let animation_manifest = json!({
        "format_version":"2",
        "header":{
            "name":"Aqua Emotes",
            "description":"Converted Aqua Bedrock emote animations.",
            "uuid":"215a190f-d54c-5f6b-9ba7-4a577e961f1c",
            "version":[1,0,0],
            "min_engine_version":[1,20,0]
        },
        "modules":[{
            "type":"resources",
            "uuid":"c16a776d-b080-5fae-9dcf-f14b9175ebed",
            "version":[1,0,0]
        }]
    });
    write_json(&output.join("manifest.json"), &animation_manifest)?;
    if let Some((_, entry)) = entries.first() {
        let icon = output.join(&entry.icon);
        if icon.is_file() {
            fs::copy(icon, output.join("pack_icon.png"))
                .map_err(|error| format!("Unable to write pack icon: {error}"))?;
        }
    }
    write_wheel_catalog(
        &output.join("wheel-catalog.tsv"),
        &entries,
        &owned,
        free_id.as_deref(),
        &config,
    )?;

    Ok(ConversionReport {
        converted: entries.len(),
        failed: failures,
        free_emote_id: free_id,
        pack_file: None,
        imported_to: None,
        warnings: vec![
            "Rotation and position sign defaults have not been verified in Bedrock.".to_string(),
            "Easing IDs were mapped from the supplied table; in-game easing has not been verified."
                .to_string(),
        ],
    })
}

pub fn zip_resource_pack(source: &Path, target: &Path) -> Result<(), String> {
    use zip::write::SimpleFileOptions;
    let file = File::create(target)
        .map_err(|error| format!("Unable to create {}: {error}", target.display()))?;
    let mut archive = zip::ZipWriter::new(file);
    let options = SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
    let mut paths = Vec::new();
    collect_files(source, source, &mut paths)?;
    paths.sort();
    for path in paths {
        let relative = path
            .strip_prefix(source)
            .map_err(|error| format!("Unable to relativize pack path: {error}"))?;
        let name = Path::new("AquaEmotes")
            .join(relative)
            .to_string_lossy()
            .replace('\\', "/");
        archive
            .start_file(name, options)
            .map_err(|error| format!("Unable to add a pack file to archive: {error}"))?;
        let mut input = File::open(&path)
            .map_err(|error| format!("Unable to read {}: {error}", path.display()))?;
        let mut buffer = Vec::new();
        input
            .read_to_end(&mut buffer)
            .map_err(|error| format!("Unable to read {}: {error}", path.display()))?;
        archive
            .write_all(&buffer)
            .map_err(|error| format!("Unable to write pack archive: {error}"))?;
    }
    archive
        .finish()
        .map_err(|error| format!("Unable to finish pack archive: {error}"))?;
    Ok(())
}

fn publish_emote_icons(source: &Path, emote_directory: &Path) -> Result<(), String> {
    let target = emote_directory.join("textures").join("emotes");
    fs::create_dir_all(&target)
        .map_err(|error| format!("Unable to create {}: {error}", target.display()))?;
    let mut copied = 0usize;
    for entry in fs::read_dir(source)
        .map_err(|error| format!("Unable to read {}: {error}", source.display()))?
    {
        let entry = entry.map_err(|error| format!("Unable to read emote icon entry: {error}"))?;
        if !entry
            .file_type()
            .map_err(|error| format!("Unable to inspect emote icon: {error}"))?
            .is_file()
        {
            continue;
        }
        let destination = target.join(entry.file_name());
        fs::copy(entry.path(), &destination).map_err(|error| {
            format!(
                "Unable to publish emote icon {}: {error}",
                destination.display()
            )
        })?;
        copied += 1;
    }
    if copied == 0 {
        return Err(format!(
            "No emote icons were generated in {}.",
            source.display()
        ));
    }
    Ok(())
}

pub fn build_and_install(input: &Path, data_directory: &Path) -> Result<ConversionReport, String> {
    let emote_directory = data_directory.join("emotes");
    fs::create_dir_all(&emote_directory).map_err(|error| {
        format!(
            "Unable to create emote data directory {}: {error}",
            emote_directory.display()
        )
    })?;
    let stamp = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_err(|error| format!("System clock is before UNIX epoch: {error}"))?
        .as_millis();
    let stage = emote_directory.join(format!("build-{}-{stamp}", std::process::id()));
    let config_path = emote_directory.join("conversion-config.json");
    let entitlements_path = emote_directory.join("entitlements.json");
    if !entitlements_path.exists() {
        fs::write(&entitlements_path, b"{\n  \"ownedEmoteIds\": []\n}\n").map_err(|error| {
            format!(
                "Unable to initialize local entitlements {}: {error}",
                entitlements_path.display()
            )
        })?;
    }
    let conversion = convert_directory(input, &stage, &entitlements_path, &config_path);
    let mut report = match conversion {
        Ok(report) => report,
        Err(error) => {
            if stage.exists() {
                fs::remove_dir_all(&stage).map_err(|cleanup| {
                    format!(
                        "{error} Also unable to remove {}: {cleanup}",
                        stage.display()
                    )
                })?;
            }
            return Err(error);
        }
    };
    if report.converted == 0 {
        fs::remove_dir_all(&stage)
            .map_err(|error| format!("Unable to remove {}: {error}", stage.display()))?;
        return Err("No emotes could be converted; no pack was installed.".to_string());
    }

    let catalog_source = stage.join("wheel-catalog.tsv");
    let catalog_target = emote_directory.join("wheel-catalog.tsv");
    let pack_path = emote_directory.join("AquaEmotes.mcpack");
    let pack_result = (|| {
        publish_emote_icons(&stage.join("textures").join("emotes"), &emote_directory)?;
        fs::copy(&catalog_source, &catalog_target).map_err(|error| {
            format!(
                "Unable to publish owned emote catalog {}: {error}",
                catalog_target.display()
            )
        })?;
        zip_resource_pack(&stage, &pack_path)?;
        crate::game::import_pack(pack_path.to_string_lossy().to_string(), false)
    })();
    let cleanup = fs::remove_dir_all(&stage);
    let imported = match pack_result {
        Ok(imported) => {
            cleanup.map_err(|error| format!("Unable to remove temporary emote build: {error}"))?;
            imported
        }
        Err(error) => {
            if let Err(cleanup_error) = cleanup {
                return Err(format!(
                    "{error} Also unable to remove temporary emote build: {cleanup_error}"
                ));
            }
            return Err(error);
        }
    };

    report.pack_file = Some(pack_path.display().to_string());
    report.imported_to = imported.imported_to;
    Ok(report)
}

fn collect_files(root: &Path, current: &Path, output: &mut Vec<PathBuf>) -> Result<(), String> {
    for entry in fs::read_dir(current)
        .map_err(|error| format!("Unable to read {}: {error}", current.display()))?
    {
        let path = entry
            .map_err(|error| format!("Unable to read pack directory entry: {error}"))?
            .path();
        if path.is_dir() {
            collect_files(root, &path, output)?;
        } else if path.is_file() && path != root.join("wheel-catalog.tsv") {
            output.push(path);
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::{
        convert_directory, parse_emotecraft, valid_ease, EntitlementProvider,
        LocalJsonEntitlementProvider,
    };
    use std::fs;
    use std::io::Read;
    use std::path::Path;
    use std::time::{SystemTime, UNIX_EPOCH};

    #[test]
    fn parses_real_version_eight_emotecraft_asset() {
        let parsed = parse_emotecraft(
            include_bytes!("../../Media/Emotes/67.emotecraft"),
            "67.emotecraft",
        )
        .expect("real asset parses");
        assert_eq!(parsed.id, "67");
        assert_eq!(parsed.display_name, "67");
        assert_eq!(parsed.author, "AhRay");
        assert_eq!(parsed.bones.len(), 6);
        assert_eq!(&parsed.icon[..8], b"\x89PNG\r\n\x1a\n");
        assert!(parsed.end_tick > 0);
    }

    #[test]
    fn parses_real_legacy_v1_emotecraft_assets() {
        for (name, bytes) in [
            (
                "blow kiss.emotecraft",
                include_bytes!("../../Media/Emotes/blow kiss.emotecraft").as_slice(),
            ),
            (
                "Meditar.emotecraft",
                include_bytes!("../../Media/Emotes/Meditar.emotecraft").as_slice(),
            ),
            (
                "Take The L.emotecraft",
                include_bytes!("../../Media/Emotes/Take The L.emotecraft").as_slice(),
            ),
        ] {
            let parsed = parse_emotecraft(bytes, name)
                .unwrap_or_else(|error| panic!("{name} should parse: {error}"));
            assert_eq!(parsed.bones.len(), 6, "{name}");
            assert!(parsed.end_tick > 0, "{name}");
            assert_eq!(&parsed.icon[..8], b"\x89PNG\r\n\x1a\n", "{name}");
        }
    }

    #[test]
    fn reports_modern_cinema_layout_as_unsupported_with_format_evidence() {
        let error = parse_emotecraft(
            include_bytes!("../../Media/Emotes/cinema.emotecraft"),
            "cinema.emotecraft",
        )
        .expect_err("modern expression-based format is not supported");
        assert!(error.contains("sub-packet 0x99 version 5"), "{error}");
        assert!(error.contains("expression/varint decoding"), "{error}");
    }

    #[test]
    fn rejects_unknown_easing_instead_of_silently_approximating() {
        assert!(valid_ease(0));
        assert!(valid_ease(29));
        assert!(!valid_ease(2));
        assert!(!valid_ease(30));
    }

    #[test]
    fn local_entitlements_are_empty_when_no_file_exists() {
        let provider = LocalJsonEntitlementProvider::load(Path::new(
            "does-not-exist-aqua-emote-entitlements.json",
        ))
        .expect("missing file means no paid entitlements");
        assert!(!provider.is_owned("locked-emote"));
        assert!(provider.owned_emote_ids().is_empty());
    }

    #[test]
    fn converts_each_source_and_reports_unsupported_layouts_without_stopping() {
        let source = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("Media")
            .join("Emotes");
        let stamp = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .expect("valid system time")
            .as_millis();
        let temporary = std::env::temp_dir().join(format!(
            "aqua-emote-conversion-{}-{stamp}",
            std::process::id()
        ));
        let output = temporary.join("pack");
        fs::create_dir_all(&temporary).expect("temporary conversion root");
        let source_count = fs::read_dir(&source)
            .expect("source folder exists")
            .filter_map(Result::ok)
            .filter(|entry| {
                entry.path().extension().is_some_and(|extension| {
                    extension
                        .to_string_lossy()
                        .eq_ignore_ascii_case("emotecraft")
                })
            })
            .count();
        fs::write(
            temporary.join("entitlements.json"),
            br#"{"ownedEmoteIds":["breakdance-flare"]}"#,
        )
        .expect("local entitlement fixture is written");
        let report = convert_directory(
            &source,
            &output,
            &temporary.join("entitlements.json"),
            &temporary.join("conversion-config.json"),
        )
        .expect("conversion report is produced even with unsupported variants");

        println!(
            "Converted {} of {source_count} emote files.",
            report.converted
        );
        for failure in &report.failed {
            println!("Failed {}: {}", failure.file, failure.error);
        }
        assert_eq!(report.converted + report.failed.len(), source_count);
        assert!(report.converted > 0);
        assert_eq!(report.free_emote_id.as_deref(), Some("67"));
        assert!(output.join("animations").is_dir());
        let catalog = fs::read_to_string(output.join("wheel-catalog.tsv"))
            .expect("owned wheel catalog is generated");
        let catalog_entries = catalog
            .lines()
            .filter(|line| line.starts_with("E\t"))
            .collect::<Vec<_>>();
        assert_eq!(report.converted, 6);
        assert_eq!(report.failed.len(), 1);
        assert_eq!(catalog_entries.len(), 6);
        assert!(catalog_entries
            .iter()
            .any(|line| line.starts_with("E\t67\t")));
        assert!(catalog_entries
            .iter()
            .any(|line| line.starts_with("E\tbreakdance-flare\t")));
        assert!(catalog_entries
            .iter()
            .any(|line| line.starts_with("E\tfall-apart\t")));
        assert!(catalog_entries
            .iter()
            .any(|line| line.starts_with("E\tblow-kiss\t")));
        assert!(catalog_entries
            .iter()
            .any(|line| line.starts_with("E\tmeditar\t")));
        assert!(catalog_entries
            .iter()
            .any(|line| line.starts_with("E\ttake-the-l\t")));
        let metadata: serde_json::Value = serde_json::from_slice(
            &fs::read(output.join("emotes-manifest.json")).expect("emote manifest is generated"),
        )
        .expect("emote manifest JSON is valid");
        let manifest_entries = metadata["emotes"]
            .as_array()
            .expect("manifest contains emote entries");
        let free_entry = manifest_entries
            .iter()
            .find(|entry| entry["id"] == "67")
            .expect("free emote is listed");
        assert_eq!(free_entry["displayName"], "67");
        assert!(free_entry["free"].as_bool().unwrap_or(false));
        assert_eq!(free_entry["price"], 0.0);
        assert!(free_entry["icon"]
            .as_str()
            .is_some_and(|icon| icon.ends_with("67.png")));
        let owned_entry = manifest_entries
            .iter()
            .find(|entry| entry["id"] == "breakdance-flare")
            .expect("owned emote is listed");
        assert!(owned_entry["author"]
            .as_str()
            .is_some_and(|author| !author.is_empty()));
        assert!(!owned_entry["free"].as_bool().unwrap_or(true));
        assert!(owned_entry["price"].is_null());
        let archive_path = temporary.join("AquaEmotes.mcpack");
        super::zip_resource_pack(&output, &archive_path).expect("resource pack is zipped");
        let archive_file = fs::File::open(&archive_path).expect("resource pack archive exists");
        let mut archive =
            zip::ZipArchive::new(archive_file).expect("resource pack archive is valid");
        assert!(archive.by_name("AquaEmotes/manifest.json").is_ok());
        assert!(archive.by_name("AquaEmotes/wheel-catalog.tsv").is_err());
        let animation_path = "AquaEmotes/animations/67.animation.json";
        let mut animation = String::new();
        archive
            .by_name(animation_path)
            .expect("free emote animation is packaged")
            .read_to_string(&mut animation)
            .expect("animation JSON is readable");
        let animation_json: serde_json::Value =
            serde_json::from_str(&animation).expect("generated animation JSON is valid");
        assert_eq!(animation_json["format_version"], "1.8.0");
        assert!(animation_json["animations"]
            .get("animation.aqua.67")
            .is_some());
        let looping_json: serde_json::Value = serde_json::from_slice(
            &fs::read(output.join("animations/breakdance-flare.animation.json"))
                .expect("looping emote animation exists"),
        )
        .expect("looping animation JSON is valid");
        assert!(looping_json["animations"]
            .get("animation.aqua.breakdance-flare.start")
            .is_some());
        assert!(looping_json["animations"]
            .get("animation.aqua.breakdance-flare.loop")
            .is_some());
        assert!(output
            .join("animation_controllers/breakdance-flare.controller.json")
            .is_file());
        let controller: serde_json::Value = serde_json::from_slice(
            &fs::read(output.join("animation_controllers/breakdance-flare.controller.json"))
                .expect("loop controller exists"),
        )
        .expect("loop controller JSON is valid");
        assert!(
            controller["animation_controllers"]["controller.animation.aqua.breakdance-flare"]
                ["states"]
                .get("exit")
                .is_some()
        );
        let enforced_config = temporary.join("enforced-config.json");
        fs::write(
            &enforced_config,
            br#"{"ENFORCE_ENTITLEMENTS":true,"rotationSigns":[1.0,1.0,-1.0],"positionSigns":[1.0,-1.0,1.0],"scale":1.0}"#,
        )
        .expect("enforced conversion config is written");
        let enforced_output = temporary.join("enforced-pack");
        let enforced_report = super::convert_directory(
            &source,
            &enforced_output,
            &temporary.join("entitlements.json"),
            &enforced_config,
        )
        .expect("enforced conversion completes");
        let enforced_catalog = fs::read_to_string(enforced_output.join("wheel-catalog.tsv"))
            .expect("enforced wheel catalog is generated");
        assert_eq!(
            enforced_catalog
                .lines()
                .filter(|line| line.starts_with("E\t"))
                .count(),
            enforced_report.converted,
            "legacy entitlement settings must not lock emotes before purchases exist"
        );
        assert!(enforced_catalog.contains("E\tbreakdance-flare\t"));
        fs::remove_dir_all(&temporary).expect("temporary conversion output removed");
    }
}
