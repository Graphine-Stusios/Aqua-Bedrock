import { useCallback, useEffect, useRef, useState, type MouseEvent } from "react";
import { invoke } from "@tauri-apps/api/core";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { open } from "@tauri-apps/plugin-dialog";
import {
  ChevronDown,
  CircleAlert,
  FolderPlus,
  Gamepad2,
  Home,
  LoaderCircle,
  LogOut,
  Minimize2,
  MonitorCog,
  PackageOpen,
  RefreshCw,
  Settings,
  ShieldCheck,
  Trash2,
  X,
} from "lucide-react";

type NavKey = "Home" | "Client" | "Settings";
type InstallationStatus =
  | "not_found"
  | "directory_found"
  | "recognized"
  | "validated_launchable";

type LaunchMode = "vanilla" | "aqua";

type Install = {
  id: string;
  kind: string;
  runtime: string;
  display_name: string;
  version: string | null;
  package_version: string | null;
  package_name: string | null;
  path: string;
  source: string;
  status: InstallationStatus;
  launchable: boolean;
  executable_path: string | null;
  package_identity: string | null;
  application_id: string | null;
  title_id: string | null;
  message: string | null;
};

type Scan = {
  status: InstallationStatus;
  installations: Install[];
  scanned_at: string;
  notes: string[];
};

type AccountState = {
  signed_in: boolean;
  display_name: string;
  email?: string | null;
  gamertag?: string | null;
  profile_image?: string | null;
  sign_in_status: string;
};

type AuthStartResult = {
  started: boolean;
  error?: string | null;
};

type AuthStatus = { pending: boolean; error: string | null };
type GameStatus = { running: boolean; pid: number | null };
type AquaOverlayStatus = {
  active: boolean;
  game_pid: number | null;
  message: string;
};

type LaunchResult = {
  mode: LaunchMode;
  launched: boolean;
  status: string;
  message: string;
  pid?: number | null;
  path?: string | null;
};

type Pack = {
  name: string;
  pack_type: string;
  version: string;
  author?: string | null;
  path: string;
  status: string;
  manifest_path: string;
  uuid: string | null;
  activation_status: string;
  error: string | null;
};

type BedrockWorld = {
  name: string;
  path: string;
  active_behavior_pack_uuids: string[];
  behavior_config_error: string | null;
};
type PackScan = {
  packs: Pack[];
  worlds: BedrockWorld[];
  folder: string;
  scanned_at: string;
};
type PackImportResult = {
  ok: boolean;
  message: string;
  imported_to: string | null;
  backup_path: string | null;
  imported_count: number;
  skipped_count: number;
};
type EmoteBuildReport = {
  converted: number;
  failed: { file: string; error: string }[];
  freeEmoteId: string | null;
  packFile: string | null;
  importedTo: string | null;
  warnings: string[];
};

const appWindow = getCurrentWindow();
const defaultAccount: AccountState = {
  signed_in: false,
  display_name: "",
  email: null,
  gamertag: null,
  profile_image: null,
  sign_in_status: "Not signed in",
};

function statusLabel(status: InstallationStatus): string {
  const labels: Record<InstallationStatus, string> = {
    not_found: "Not found",
    directory_found: "Folder found",
    recognized: "Recognized",
    validated_launchable: "Validated",
  };
  return labels[status];
}

export default function App() {
  const [page, setPage] = useState<NavKey>("Home");
  const [scan, setScan] = useState<Scan | null>(null);
  const [scanLoading, setScanLoading] = useState(true);
  const [scanError, setScanError] = useState("");
  const [savedInstallations, setSavedInstallations] = useState<Install[]>([]);
  const [packs, setPacks] = useState<PackScan | null>(null);
  const [packsLoading, setPacksLoading] = useState(true);
  const [packsError, setPacksError] = useState("");
  const [selectedWorldPath, setSelectedWorldPath] = useState("");
  const [account, setAccount] = useState<AccountState>(defaultAccount);
  const [accountLoading, setAccountLoading] = useState(true);
  const [accountMenuOpen, setAccountMenuOpen] = useState(false);
  const [authPending, setAuthPending] = useState(false);
  const [authError, setAuthError] = useState("");
  const [launching, setLaunching] = useState(false);
  const [launchMode, setLaunchMode] = useState<LaunchMode>("vanilla");
  const [gameRunning, setGameRunning] = useState(false);
  const [gamePid, setGamePid] = useState<number | null>(null);
  const [gameStatusError, setGameStatusError] = useState("");
  const [launchResult, setLaunchResult] = useState<LaunchResult | null>(null);
  const [overlayStatus, setOverlayStatus] = useState("Idle");
  const [overlayError, setOverlayError] = useState("");
  const [installationBusy, setInstallationBusy] = useState(false);
  const [installationError, setInstallationError] = useState("");
  const [packOperationBusy, setPackOperationBusy] = useState(false);
  const [packOperationMessage, setPackOperationMessage] = useState("");
  const [packOperationError, setPackOperationError] = useState("");
  const [emoteBuildBusy, setEmoteBuildBusy] = useState(false);
  const [emoteBuildMessage, setEmoteBuildMessage] = useState("");
  const [emoteBuildError, setEmoteBuildError] = useState("");
  const authPollTimer = useRef<number | null>(null);
  const authTimeoutTimer = useRef<number | null>(null);
  const authObservedPending = useRef(false);
  const gameWasRunning = useRef(false);

  const nav = [
    { name: "Home" as const, icon: Home },
    { name: "Client" as const, icon: PackageOpen },
    { name: "Settings" as const, icon: Settings },
  ];

  const availableInstallations = [
    ...(scan?.installations ?? []),
    ...savedInstallations.filter(
      (saved) => !scan?.installations.some((detected) => detected.id === saved.id),
    ),
  ];
  const installation =
    availableInstallations.find((item) => item.status === "validated_launchable") ??
    availableInstallations.find((item) => item.status === "recognized") ??
    availableInstallations[0] ??
    null;
  const launchable = installation?.launchable === true;
  const accountInitials =
    account.display_name
      .split(" ")
      .filter(Boolean)
      .slice(0, 2)
      .map((part) => part[0]?.toUpperCase() ?? "")
      .join("") || "A";

  const loadInstallations = async () => {
    setScanLoading(true);
    setScanError("");
    try {
      const result = await invoke<Scan>("detect_installations");
      setScan(result);
    } catch (error) {
      setScanError(String(error));
      setScan({
        status: "not_found",
        installations: [],
        scanned_at: new Date().toISOString(),
        notes: [String(error)],
      });
    } finally {
      setScanLoading(false);
    }
  };

  const loadSavedInstallations = async () => {
    try {
      setSavedInstallations(await invoke<Install[]>("get_saved_installations"));
    } catch (error) {
      setInstallationError(String(error));
    }
  };

  const loadAccount = async () => {
    try {
      const result = await invoke<AccountState>("get_account_state");
      setAccount(result || defaultAccount);
      if (result?.signed_in) setAuthError("");
    } catch (error) {
      setAccount(defaultAccount);
      setAuthError(String(error));
    } finally {
      setAccountLoading(false);
    }
  };

  const loadGameStatus = async () => {
    try {
      const result = await invoke<GameStatus>("get_game_status");
      setGameRunning(result.running);
      setGamePid(result.pid);
      setGameStatusError("");
      if (!result.running && gameWasRunning.current) {
        setLaunchResult({
          launched: false,
          status: "Stopped",
          message: "Minecraft is no longer running.",
          mode: "vanilla",
          pid: null,
          path: null,
        });
        setOverlayStatus("Minecraft closed");
        setOverlayError("");
        void invoke("stop_aqua_overlay").catch((error) =>
          setOverlayError(String(error)),
        );
      }
      gameWasRunning.current = result.running;
      if (result.running && launchMode === "aqua" && !launching) {
        try {
          const status = await invoke<AquaOverlayStatus>("get_aqua_overlay_status");
          setOverlayStatus(status.active ? "Aqua active" : "Aqua unavailable");
          setOverlayError(status.active ? "" : status.message);
        } catch (error) {
          setOverlayStatus("Aqua unavailable");
          setOverlayError(String(error));
        }
      }
    } catch (error) {
      setGameStatusError(String(error));
    }
  };

  const loadPacks = useCallback(async () => {
    setPacksLoading(true);
    setPacksError("");
    try {
      const result = await invoke<PackScan>("scan_packs");
      setPacks(result);
      setSelectedWorldPath((current) =>
        result.worlds.some((world) => world.path === current)
          ? current
          : (result.worlds[0]?.path ?? ""),
      );
    } catch (error) {
      setPacks({
        packs: [],
        worlds: [],
        folder: "",
        scanned_at: new Date().toISOString(),
      });
      setPacksError(String(error));
    } finally {
      setPacksLoading(false);
    }
  }, []);

  const importPackPath = useCallback(
    async (filePath: string) => {
      setPackOperationBusy(true);
      setPackOperationMessage("");
      setPackOperationError("");
      try {
        const result = await invoke<PackImportResult>("import_pack", {
          filePath,
          backupExisting: true,
        });
        if (!result.ok) {
          setPackOperationError(result.message);
          return;
        }
        setPackOperationMessage(result.message);
        await loadPacks();
      } catch (error) {
        setPackOperationError(String(error));
      } finally {
        setPackOperationBusy(false);
      }
    },
    [loadPacks],
  );

  useEffect(() => {
    void loadInstallations();
    void loadSavedInstallations();
    void loadAccount();
    void loadGameStatus();
    void loadPacks();
  }, []);

  useEffect(() => {
    let disposed = false;
    let unlisten: (() => void) | undefined;
    void appWindow
      .onDragDropEvent((event) => {
        if (event.payload.type !== "drop") return;
        const supported = event.payload.paths.filter((path) =>
          /\.(mcpack|mcaddon|mcworld|mctemplate)$/i.test(path),
        );
        if (supported.length === 0) {
          setPackOperationError(
            "Drop a .mcpack, .mcaddon, .mcworld, or .mctemplate file to import it.",
          );
          return;
        }
        void (async () => {
          for (const path of supported) await importPackPath(path);
        })();
      })
      .then((stopListening) => {
        if (disposed) stopListening();
        else unlisten = stopListening;
      })
      .catch((error) => setPackOperationError(`File drop is unavailable: ${String(error)}`));
    return () => {
      disposed = true;
      unlisten?.();
    };
  }, [importPackPath]);

  useEffect(() => {
    const timer = window.setInterval(() => void loadAccount(), 5000);
    return () => window.clearInterval(timer);
  }, []);

  useEffect(() => {
    const timer = window.setInterval(() => void loadGameStatus(), 2000);
    return () => window.clearInterval(timer);
  }, [launchResult, launchMode, launching]);

  useEffect(
    () => () => {
      if (authPollTimer.current) window.clearInterval(authPollTimer.current);
      if (authTimeoutTimer.current) window.clearTimeout(authTimeoutTimer.current);
    },
    [],
  );

  const startDragging = (event: MouseEvent<HTMLElement>) => {
    const target = event.target as HTMLElement | null;
    if (target?.closest("button, input, select, textarea, a")) return;
    void appWindow.startDragging();
  };

  const attachAquaOverlay = async (pid: number | null) => {
    if (launchMode !== "aqua") return;
    if (!pid || !installation?.executable_path) {
      setOverlayStatus("Aqua unavailable");
      setOverlayError(
        "Minecraft is running, but Aqua could not verify its process ID and installed executable path.",
      );
      return;
    }

    setOverlayStatus("Starting Aqua");
    setOverlayError("");
    setEmoteBuildError("");
    let emoteSetupError = "";
    try {
      try {
        const report = await invoke<EmoteBuildReport | null>("ensure_emote_pack");
        if (report) {
          const failures = report.failed
            .map(({ file, error }) => `${file}: ${error}`)
            .join(" | ");
          setEmoteBuildMessage(
            `${report.converted} converted; ${report.failed.length} failed. ` +
              `Free emote: ${report.freeEmoteId ?? "unavailable"}. ` +
              `${report.importedTo ? `Imported to ${report.importedTo}. ` : ""}` +
              "Enable it from the Add-ons library; it will not play in-game without a supported game-side trigger. " +
              report.warnings.join(" "),
          );
          setEmoteBuildError(failures);
          await loadPacks();
        }
      } catch (error) {
        const message = String(error);
        emoteSetupError = message;
        setEmoteBuildError(message);
        setOverlayError(`Emote pack setup failed; Aqua will still start. ${message}`);
      }
      await invoke("start_aqua_overlay", {
        gamePid: pid,
        installPath: installation.path,
      });
      setOverlayStatus(
        emoteSetupError
          ? "Aqua active; emote setup needs attention"
          : "Aqua active",
      );
    } catch (error) {
      setOverlayStatus("Aqua unavailable");
      setOverlayError(String(error));
    }
  };

  const handleLaunch = async () => {
    if (launching || (gameRunning && launchMode === "vanilla")) return;
    setLaunching(true);
    setLaunchResult(null);
    setGameStatusError("");
    setOverlayError("");
    setOverlayStatus(launchMode === "aqua" ? "Starting Minecraft" : "Idle");
    try {
      const result = await invoke<LaunchResult>("launch_game", {
        mode: launchMode,
        path: installation?.path ?? null,
      });
      setLaunchResult(result);
      if (result.status === "Running") {
        gameWasRunning.current = true;
        setGameRunning(true);
        setGamePid(result.pid ?? null);
        await attachAquaOverlay(result.pid ?? null);
        setLaunching(false);
      } else if (result.launched) {
        let detected = false;
        for (let attempt = 0; attempt < 45; attempt += 1) {
          await new Promise((resolve) => window.setTimeout(resolve, 1000));
          const status = await invoke<GameStatus>("get_game_status");
          setGameRunning(status.running);
          setGamePid(status.pid);
          gameWasRunning.current = status.running;
          if (status.running) {
            detected = true;
            setLaunchResult({
              ...result,
              status: "Running",
              message: `Minecraft is running${status.pid ? ` (PID ${status.pid})` : ""}.`,
              pid: status.pid,
            });
            break;
          }
        }
        if (!detected) {
          setLaunchResult({
            mode: launchMode,
            launched: false,
            status: "Launch not confirmed",
            message:
              "Windows accepted the activation request, but Minecraft did not appear in the process list within 45 seconds. Check the Microsoft Store or Xbox app for package or sign-in errors, then try again.",
            pid: null,
            path: result.path,
          });
        }
        if (detected) {
          const currentStatus = await invoke<GameStatus>("get_game_status");
          await attachAquaOverlay(currentStatus.pid);
        } else if (launchMode === "aqua") {
          setOverlayStatus("Aqua unavailable");
          setOverlayError("Minecraft did not start, so the Aqua overlay was not started.");
        }
        await loadInstallations();
        setLaunching(false);
      } else {
        setLaunching(false);
      }
    } catch (error) {
      setLaunchResult({
        mode: launchMode,
        launched: false,
        status: "Failed",
        message: String(error),
        pid: null,
        path: null,
      });
      setLaunching(false);
    }
  };

  const handleLogin = async () => {
    setAuthError("");
    setAccountMenuOpen(false);
    authObservedPending.current = false;
    setAuthPending(true);
    try {
      const auth = await invoke<AuthStartResult>("start_microsoft_auth");
      if (!auth.started || auth.error) {
        setAuthError(auth.error || "Microsoft sign-in could not be started.");
        setAuthPending(false);
        return;
      }
      authObservedPending.current = true;
      authPollTimer.current = window.setInterval(async () => {
        try {
          const status = await invoke<AuthStatus>("get_auth_status");
          if (status.pending) {
            authObservedPending.current = true;
            return;
          }
          if (authPollTimer.current) window.clearInterval(authPollTimer.current);
          if (authTimeoutTimer.current) window.clearTimeout(authTimeoutTimer.current);
          setAuthPending(false);
          if (status.error) {
            setAuthError(status.error);
            return;
          }
          if (authObservedPending.current) await loadAccount();
        } catch (error) {
          setAuthError(String(error));
          setAuthPending(false);
          if (authPollTimer.current) window.clearInterval(authPollTimer.current);
        }
      }, 1000);
      authTimeoutTimer.current = window.setTimeout(() => {
        if (authPollTimer.current) window.clearInterval(authPollTimer.current);
        setAuthPending(false);
        setAuthError((current) =>
          current || "Microsoft sign-in timed out. Please try again.",
        );
      }, 180000);
    } catch (error) {
      setAuthError(String(error));
      setAuthPending(false);
    }
  };

  const handleSignOut = async () => {
    setAccountMenuOpen(false);
    try {
      await invoke("sign_out_microsoft");
    } catch (error) {
      setAuthError(String(error));
      return;
    }
    setAccount(defaultAccount);
    setAuthError("");
  };

  const addInstallation = async () => {
    setInstallationError("");
    setInstallationBusy(true);
    try {
      const result = await invoke<Install | null>("select_and_add_installation");
      if (result) {
        await loadSavedInstallations();
        await loadInstallations();
      }
    } catch (error) {
      setInstallationError(String(error));
    } finally {
      setInstallationBusy(false);
    }
  };

  const removeInstallation = async (id: string) => {
    setInstallationBusy(true);
    try {
      setSavedInstallations(
        await invoke<Install[]>("remove_saved_installation", { id }),
      );
    } catch (error) {
      setInstallationError(String(error));
    } finally {
      setInstallationBusy(false);
    }
  };

  const revalidateInstallation = async (id: string) => {
    setInstallationBusy(true);
    try {
      const result = await invoke<Install>("check_saved_installation", { id });
      setSavedInstallations((current) =>
        current.map((item) => (item.id === id ? result : item)),
      );
      await loadInstallations();
    } catch (error) {
      setInstallationError(String(error));
    } finally {
      setInstallationBusy(false);
    }
  };

  const handleImport = async () => {
    try {
      const filePath = await open({
        multiple: false,
        filters: [
          {
            name: "Bedrock content",
            extensions: ["mcpack", "mcaddon", "mcworld", "mctemplate"],
          },
        ],
      });
      if (!filePath) return;
      await importPackPath(filePath);
    } catch (error) {
      setPackOperationError(String(error));
    }
  };

  const togglePack = async (pack: Pack, enabled: boolean) => {
    setPackOperationBusy(true);
    setPackOperationMessage("");
    setPackOperationError("");
    try {
      const world =
        pack.pack_type === "Behavior pack"
          ? packs?.worlds.find((item) => item.path === selectedWorldPath)
          : undefined;
      await invoke("set_pack_enabled", {
        packPath: pack.path,
        enabled,
        worldPath: pack.pack_type === "Behavior pack" ? selectedWorldPath || null : null,
      });
      setPackOperationMessage(
        `${pack.name} ${enabled ? "enabled" : "disabled"}${
          world ? ` for ${world.name}` : " globally"
        }.`,
      );
      await loadPacks();
    } catch (error) {
      setPackOperationError(String(error));
    } finally {
      setPackOperationBusy(false);
    }
  };

  const deletePack = async (pack: Pack) => {
    if (
      !window.confirm(
        `Delete "${pack.name}" (${pack.pack_type}, ${pack.version}) from the Bedrock pack library?`,
      )
    ) {
      return;
    }
    setPackOperationBusy(true);
    setPackOperationMessage("");
    setPackOperationError("");
    try {
      await invoke("remove_pack", { packPath: pack.path });
      setPackOperationMessage(`${pack.name} was removed from the pack library.`);
      await loadPacks();
    } catch (error) {
      setPackOperationError(String(error));
    } finally {
      setPackOperationBusy(false);
    }
  };

  const buildAndInstallEmotePack = async () => {
    setEmoteBuildBusy(true);
    setEmoteBuildMessage("");
    setEmoteBuildError("");
    try {
      const report = await invoke<EmoteBuildReport>("build_emote_pack");
      const failures = report.failed
        .map(({ file, error }) => `${file}: ${error}`)
        .join(" | ");
      setEmoteBuildMessage(
        `${report.converted} converted; ${report.failed.length} failed. ` +
          `Free emote: ${report.freeEmoteId ?? "unavailable"}. ` +
          `${report.importedTo ? `Imported to ${report.importedTo}. ` : ""}` +
          "Enable it from the Add-ons library. Game-side emote playback is unavailable. " +
          report.warnings.join(" "),
      );
      if (failures) setEmoteBuildError(failures);
      await loadPacks();
    } catch (error) {
      setEmoteBuildError(String(error));
    } finally {
      setEmoteBuildBusy(false);
    }
  };

  const launchFailed =
    Boolean(gameStatusError) ||
    Boolean(
      launchResult &&
        ["Failed", "Not found", "Unsupported", "Launch not confirmed"].includes(
          launchResult.status,
        ),
    );
  const launchState = launchFailed
    ? "Failed"
    : launching
      ? "Launching"
      : gameRunning
        ? `Running${gamePid ? ` · PID ${gamePid}` : ""}`
        : "Idle";

  return (
    <div className="app-window">
      <header className="topbar" onMouseDown={startDragging}>
        <div className="topbar-left">
          <div className="brand-mark">A</div>
          <div className="brand-copy">
            <strong>Aqua</strong>
            <span>Bedrock</span>
          </div>
        </div>

        <nav className="top-nav" aria-label="Primary navigation">
          {nav.map(({ name, icon: Icon }) => (
            <button
              key={name}
              type="button"
              className={`nav-chip ${page === name ? "active" : ""}`}
              onClick={() => setPage(name)}
            >
              <Icon size={16} />
              <span>{name}</span>
            </button>
          ))}
        </nav>

        <div className="topbar-right">
          <div className="account-menu">
            <button
              type="button"
              className="account-trigger"
              onClick={() => setAccountMenuOpen((value) => !value)}
              aria-expanded={accountMenuOpen}
            >
              <span className="profile-pill">
                {account.profile_image ? (
                  <img src={account.profile_image} alt="" />
                ) : (
                  <span>{accountLoading ? "..." : accountInitials}</span>
                )}
              </span>
              <span className="account-copy">
                <strong>
                  {accountLoading
                    ? "Loading"
                    : account.signed_in
                      ? account.display_name || "Microsoft account"
                      : authPending
                        ? "Signing in..."
                        : "Sign in"}
                </strong>
                <small>
                  {accountLoading
                    ? "Checking account"
                    : account.signed_in
                      ? account.gamertag || account.email || "Signed in"
                      : "Microsoft account"}
                </small>
              </span>
              <ChevronDown size={14} className={accountMenuOpen ? "open" : ""} />
            </button>

            {accountMenuOpen && (
              <div className="account-dropdown">
                {accountLoading ? (
                  <div className="dropdown-row">
                    <span>Loading account state</span>
                  </div>
                ) : account.signed_in ? (
                  <>
                    <div className="dropdown-row">
                      <span>Signed in as</span>
                      <strong>{account.display_name || "Microsoft account"}</strong>
                    </div>
                    <button
                      type="button"
                      className="dropdown-action danger"
                      onClick={() => void handleSignOut()}
                    >
                      <LogOut size={14} />
                      Sign out
                    </button>
                  </>
                ) : (
                  <button
                    type="button"
                    className="dropdown-action primary"
                    onClick={() => void handleLogin()}
                    disabled={authPending}
                  >
                    {authPending ? (
                      <LoaderCircle size={14} className="spin" />
                    ) : (
                      <ShieldCheck size={14} />
                    )}
                    {authPending ? "Waiting for Microsoft" : "Sign in with Microsoft"}
                  </button>
                )}
              </div>
            )}
          </div>
          <div className="window-controls">
            <button
              type="button"
              className="titlebar-button"
              onMouseDown={(event) => event.stopPropagation()}
              onClick={() => void appWindow.minimize()}
              aria-label="Minimize"
            >
              <Minimize2 size={14} />
            </button>
            <button
              type="button"
              className="titlebar-button close-button"
              onMouseDown={(event) => event.stopPropagation()}
              onClick={() => void appWindow.close()}
              aria-label="Close"
            >
              <X size={15} />
            </button>
          </div>
        </div>
      </header>

      <main className="content-shell">
        {page === "Home" && (
          <section className="page home-page">
            <div className="hero-card">
              <div className="hero-copy">
                <div className="game-mark">
                  <Gamepad2 size={28} />
                </div>
                <div>
                  <span className="eyebrow">Aqua Bedrock</span>
                  <h1>Minecraft for Windows</h1>
                  <p>
                    {installation
                      ? installation.message || "Minecraft installation state verified by Aqua."
                      : "No Minecraft for Windows installation was detected on this PC."}
                  </p>
                </div>
              </div>

              <aside className="launch-panel">
                <div className="mode-selector" aria-label="Game launch mode">
                  <button
                    type="button"
                    className={launchMode === "vanilla" ? "selected" : ""}
                    aria-pressed={launchMode === "vanilla"}
                    disabled={launching}
                    onClick={() => setLaunchMode("vanilla")}
                  >
                    Vanilla
                  </button>
                  <button
                    type="button"
                    className={launchMode === "aqua" ? "selected" : ""}
                    aria-pressed={launchMode === "aqua"}
                    disabled={launching}
                    onClick={() => setLaunchMode("aqua")}
                  >
                    Aqua
                  </button>
                </div>
                <div className="launch-state">
                  <span>Launch status</span>
                  <strong>
                    {launching && <LoaderCircle size={14} className="spin" />}
                    {launchState}
                  </strong>
                </div>
                {launchMode === "aqua" && (
                  <div className="launch-state overlay-launch-state">
                    <span>Aqua client</span>
                    <strong>{overlayStatus}</strong>
                  </div>
                )}
                <button
                  type="button"
                  className="launch-button"
                  onClick={() => void handleLaunch()}
                  disabled={
                    launching ||
                    (!launchable && !gameRunning) ||
                    (gameRunning && launchMode === "vanilla")
                  }
                >
                  {launching
                    ? "Starting..."
                    : launchMode === "aqua"
                      ? gameRunning
                        ? "Attach Aqua"
                        : "Launch Aqua"
                      : "Launch Vanilla"}
                </button>
                <p className="launch-caption">
                  {launchMode === "aqua"
                    ? "Starts Minecraft through GDK, then loads Aqua's in-game client (a DLL) into the Minecraft process so the HUD and menu draw inside the game. A separate companion window is used only if the in-game client is not installed."
                    : installation?.kind === "gdk"
                      ? "Minecraft opens through its verified Windows GDK package activation."
                      : "Minecraft opens through its registered Windows package activation."}
                </p>
                {gameRunning && (
                  <span className="launch-caption">Minecraft is already running.</span>
                )}
                {installation && !launchable && (
                  <button
                    type="button"
                    className="launch-link"
                    onClick={() => setPage("Settings")}
                  >
                    Manage installation
                  </button>
                )}
              </aside>
            </div>

            <div className="detail-grid">
              <article className="card">
                <div className="card-heading">
                  <Gamepad2 size={16} />
                  <h3>Installation</h3>
                  {installation && (
                    <span
                      className={`status-badge ${launchable ? "valid" : "warning"}`}
                    >
                      {statusLabel(installation.status)}
                    </span>
                  )}
                </div>
                {scanLoading ? (
                  <div className="empty-state">
                    <LoaderCircle size={16} className="spin" />
                    Scanning for Bedrock installations...
                  </div>
                ) : scanError ? (
                  <div className="empty-state">
                    <CircleAlert size={16} />
                    <span>{scanError}</span>
                  </div>
                ) : installation ? (
                  <dl className="meta-list">
                    <div>
                      <dt>Edition</dt>
                      <dd>{installation.display_name}</dd>
                    </div>
                    <div>
                      <dt>Version</dt>
                      <dd>{installation.version || "Unknown"}</dd>
                    </div>
                    <div>
                      <dt>Source</dt>
                      <dd>{installation.source}</dd>
                    </div>
                    <div>
                      <dt>Runtime</dt>
                      <dd>{installation.runtime}</dd>
                    </div>
                    {installation.package_version &&
                      installation.package_version !== installation.version && (
                        <div>
                          <dt>Package version</dt>
                          <dd>{installation.package_version}</dd>
                        </div>
                      )}
                    <div>
                      <dt>Launch method</dt>
                      <dd>
                        {installation.kind === "gdk"
                          ? "Windows GDK app activation"
                          : installation.executable_path
                            ? "App executable"
                            : "Legacy package activation"}
                      </dd>
                    </div>
                  </dl>
                ) : (
                  <div className="empty-state">
                    <CircleAlert size={16} />
                    No supported Bedrock installation detected.
                  </div>
                )}
              </article>

              <article className="card">
                <div className="card-heading">
                  <ShieldCheck size={16} />
                  <h3>Launcher Microsoft identity</h3>
                  <span className={`status-badge ${account.signed_in ? "valid" : "neutral"}`}>
                    {accountLoading
                      ? "Loading"
                      : account.signed_in
                        ? "Signed in"
                        : authPending
                          ? "Authenticating"
                          : "Signed out"}
                  </span>
                </div>
                <p className="section-note account-note">
                  This account is used by Aqua for launcher sign-in. Minecraft opens through
                  Windows and uses its own Microsoft/Xbox game profile.
                </p>
                {accountLoading ? (
                  <div className="empty-state">Checking local account state...</div>
                ) : account.signed_in ? (
                  <dl className="meta-list">
                    <div>
                      <dt>Account</dt>
                      <dd>{account.display_name || "Microsoft account"}</dd>
                    </div>
                    <div>
                      <dt>Email</dt>
                      <dd>{account.email || "Not provided"}</dd>
                    </div>
                  </dl>
                ) : (
                  <div className="account-empty">
                    <p>{account.sign_in_status || "Sign in to enable the launcher."}</p>
                    <button
                      type="button"
                      className="secondary-button"
                      onClick={() => void handleLogin()}
                      disabled={authPending}
                    >
                      {authPending ? "Waiting for Microsoft" : "Sign in"}
                    </button>
                  </div>
                )}
                {authError && <p className="inline-error">{authError}</p>}
              </article>
            </div>

          </section>
        )}

        {page === "Client" && (
          <section className="page inner-page">
            <div className="section-header">
              <div>
                <span className="eyebrow">Client</span>
                <h2>In-game client</h2>
              </div>
              <span
                className={`status-badge ${
                  overlayStatus === "Aqua active" ? "valid" : "warning"
                }`}
              >
                {overlayStatus}
              </span>
            </div>

            <article className="card overview-card">
              <div className="card-heading">
                <MonitorCog size={16} />
                <h3>Client status</h3>
              </div>
              <div className="status-grid">
                <div className="status-cell">
                  <span>Aqua client</span>
                  <strong>{overlayStatus}</strong>
                </div>
                <div className="status-cell">
                  <span>Minecraft process</span>
                  <strong>{gameRunning ? `PID ${gamePid ?? "unknown"}` : "Not running"}</strong>
                </div>
                <div className="status-cell">
                  <span>Integration type</span>
                  <strong>In-game DLL (companion window fallback)</strong>
                </div>
              </div>
              <p className="section-note">
                Aqua loads a DLL into Minecraft and draws the HUD and menu on the game's own
                swap chain, so they are visible to screen capture and work in fullscreen. FPS is
                measured from the game's own frames; keys and mouse buttons are read only while
                Minecraft is focused. Aqua hooks the graphics present call and does not read or
                change world or player data. Some servers restrict injected clients, so check a
                server's rules before joining.
              </p>
              {overlayError && <p className="inline-error">{overlayError}</p>}
            </article>

            <div className="detail-grid">
              <article className="card">
                <div className="card-heading">
                  <PackageOpen size={16} />
                  <h3>Modules</h3>
                </div>
                <div className="module-list">
                  {[
                    ["ClickGUI and HUD", "Implemented · in-game verification required"],
                    ["Right Shift toggle", "Registered hotkey · verification required"],
                    ["Transparent composition", "DirectComposition · visual verification required"],
                    ["Minecraft telemetry", "DXGI ETW present events · helper process"],
                    ["Game-process modification", "Not used"],
                  ].map(([name, status]) => (
                    <div className="module-row" key={name}>
                      <strong>{name}</strong>
                      <span>{status}</span>
                    </div>
                  ))}
                </div>
              </article>
            </div>
          </section>
        )}

        {page === "Settings" && (
          <section className="page inner-page">
            <div className="section-header">
              <div>
                <span className="eyebrow">Settings</span>
                <h2>Launcher configuration</h2>
              </div>
            </div>

            <div className="settings-layout">
              <aside className="settings-summary card">
                <h3>General</h3>
                <div className="settings-row">
                  <span>Theme</span>
                  <strong>Dark</strong>
                </div>
                <div className="settings-row">
                  <span>Window</span>
                  <strong>Resizable</strong>
                </div>
                <h3>Account</h3>
                <div className="settings-row">
                  <span>Status</span>
                  <strong>{account.signed_in ? "Connected" : "Not connected"}</strong>
                </div>
                <button
                  type="button"
                  className={`secondary-button ${account.signed_in ? "danger" : ""}`}
                  onClick={() =>
                    account.signed_in ? void handleSignOut() : void handleLogin()
                  }
                >
                  {account.signed_in ? "Sign out" : "Sign in"}
                </button>
              </aside>

              <div className="settings-content">
                <article className="card microsoft-settings">
                  <div className="card-heading">
                    <ShieldCheck size={16} />
                    <h3>Microsoft sign-in</h3>
                    <span
                      className={`status-badge ${account.signed_in ? "valid" : "neutral"}`}
                    >
                      {account.signed_in ? "Connected" : "Not connected"}
                    </span>
                  </div>
                  <p className="section-note">
                    This launcher profile is separate from the Xbox/Minecraft account that
                    the game uses. The current OAuth flow does not establish an Xbox Live
                    or XSTS session.
                  </p>
                  {!account.signed_in && (
                    <p className="section-note">
                      Sign-in requires Aqua's Microsoft public-client app registration. If
                      it is not configured for this build, Aqua will explain what is missing.
                    </p>
                  )}
                  {authError && <p className="inline-error">{authError}</p>}
                </article>

                <article className="card">
                  <div className="card-heading">
                    <Gamepad2 size={16} />
                    <h3>Minecraft installation</h3>
                  </div>
                  <p className="section-note">
                    Aqua validates detected folders without modifying the Minecraft package.
                  </p>
                  <div className="settings-actions">
                    <button
                      type="button"
                      className="secondary-button"
                      onClick={() => void loadInstallations()}
                    >
                      <RefreshCw size={14} />
                      Scan drives
                    </button>
                    <button
                      type="button"
                      className="primary-button"
                      onClick={() => void addInstallation()}
                      disabled={installationBusy}
                    >
                      <FolderPlus size={14} />
                      {installationBusy ? "Working..." : "Add location"}
                    </button>
                  </div>

                  {installationError && (
                    <p className="inline-error">{installationError}</p>
                  )}
                  {availableInstallations.length ? (
                    <ul className="installation-list">
                      {availableInstallations.map((item) => (
                        <li key={item.id}>
                          <div className="installation-copy">
                            <strong>{item.display_name}</strong>
                            <span>
                              {statusLabel(item.status)}
                              {item.version ? ` · ${item.version}` : ""}
                            </span>
                          </div>
                          {savedInstallations.some((saved) => saved.id === item.id) && (
                            <div className="installation-actions">
                              <button
                                type="button"
                                className="icon-button"
                                onClick={() => void revalidateInstallation(item.id)}
                                aria-label="Revalidate installation"
                              >
                                <RefreshCw size={14} />
                              </button>
                              <button
                                type="button"
                                className="icon-button danger"
                                onClick={() => void removeInstallation(item.id)}
                                aria-label="Remove saved installation"
                              >
                                <Trash2 size={14} />
                              </button>
                            </div>
                          )}
                        </li>
                      ))}
                    </ul>
                  ) : (
                    <div className="empty-state">No manually saved locations.</div>
                  )}
                </article>

                <article className="card">
                  <div className="card-heading">
                    <PackageOpen size={16} />
                    <h3>Add-ons</h3>
                  </div>
                  <div className="settings-row">
                    <span>Detected packs</span>
                    <strong>{packsLoading ? "Scanning..." : (packs?.packs.length ?? 0)}</strong>
                  </div>
                  {packsError && <p className="inline-error">{packsError}</p>}
                  <div className="settings-actions">
                    <button
                      type="button"
                      className="secondary-button"
                      onClick={() => void loadPacks()}
                      disabled={packsLoading}
                    >
                      {packsLoading ? "Scanning..." : "Scan packs"}
                    </button>
                    <button
                      type="button"
                      className="primary-button"
                      onClick={() => void handleImport()}
                      disabled={packOperationBusy}
                    >
                      {packOperationBusy ? "Working..." : "Import content"}
                    </button>
                  </div>
                  {gameRunning && (
                    <p className="inline-note">
                      Pack archives can be installed while Minecraft runs. Close Minecraft
                      before importing worlds/templates, activating packs, or deleting content.
                    </p>
                  )}
                  <p className="inline-note">
                    Supports .mcpack, .mcaddon, .mcworld, and .mctemplate files. You can also
                    drop files onto Aqua.
                  </p>
                  {packOperationMessage && (
                    <p className="inline-note">{packOperationMessage}</p>
                  )}
                  {packOperationError && (
                    <p className="inline-error">{packOperationError}</p>
                  )}
                  {packs?.worlds.length ? (
                    <div className="settings-row pack-world-selector">
                      <span>World for behavior packs</span>
                      <select
                        className="pack-world-select"
                        value={selectedWorldPath}
                        onChange={(event) => setSelectedWorldPath(event.target.value)}
                        disabled={packOperationBusy || gameRunning}
                      >
                        {packs.worlds.map((world) => (
                          <option key={world.path} value={world.path}>
                            {world.name}
                          </option>
                        ))}
                      </select>
                    </div>
                  ) : null}
                  {packs?.worlds.find((world) => world.path === selectedWorldPath)
                    ?.behavior_config_error && (
                    <p className="inline-error">
                      {
                        packs.worlds.find((world) => world.path === selectedWorldPath)
                          ?.behavior_config_error
                      }
                    </p>
                  )}
                  {packs?.packs.length ? (
                    <ul className="pack-list">
                      {packs.packs.map((pack) => {
                        const selectedWorld = packs.worlds.find(
                          (world) => world.path === selectedWorldPath,
                        );
                        const behaviorPackEnabled = Boolean(
                          pack.uuid &&
                            selectedWorld?.active_behavior_pack_uuids.includes(
                              pack.uuid.toLowerCase(),
                            ),
                        );
                        return (
                          <li key={pack.path} className="pack-row">
                            <div className="pack-copy">
                              <strong>{pack.name}</strong>
                              <span>
                                {pack.pack_type} · {pack.version}
                                {pack.pack_type === "Behavior pack"
                                  ? ` · ${
                                      selectedWorld
                                        ? behaviorPackEnabled
                                          ? "Enabled for world"
                                          : "Disabled for world"
                                        : "No world selected"
                                    }`
                                  : ` · ${pack.activation_status}`}
                              </span>
                              {pack.error && <small>{pack.error}</small>}
                            </div>
                            <div className="pack-actions">
                              {pack.pack_type === "Resource pack" &&
                                pack.status === "Valid" &&
                                pack.activation_status !== "Unavailable" && (
                                  <button
                                    type="button"
                                    className="secondary-button"
                                    onClick={() =>
                                      void togglePack(
                                        pack,
                                        pack.activation_status !== "Enabled",
                                      )
                                    }
                                    disabled={packOperationBusy || gameRunning}
                                  >
                                    {pack.activation_status === "Enabled"
                                      ? "Disable"
                                      : "Enable"}
                                  </button>
                                )}
                              {pack.pack_type === "Behavior pack" &&
                                pack.status === "Valid" && (
                                  <button
                                    type="button"
                                    className="secondary-button"
                                    onClick={() =>
                                      void togglePack(pack, !behaviorPackEnabled)
                                    }
                                    disabled={
                                      packOperationBusy ||
                                      gameRunning ||
                                      !selectedWorld ||
                                      Boolean(selectedWorld.behavior_config_error)
                                    }
                                  >
                                    {behaviorPackEnabled ? "Disable" : "Enable"}
                                  </button>
                                )}
                              <button
                                type="button"
                                className="icon-button danger"
                                aria-label={`Delete ${pack.name}`}
                                onClick={() => void deletePack(pack)}
                                disabled={packOperationBusy || gameRunning}
                              >
                                <Trash2 size={14} />
                              </button>
                            </div>
                          </li>
                        );
                      })}
                    </ul>
                  ) : (
                    <div className="empty-state">
                      {packsLoading ? "Scanning the Bedrock pack library..." : "No installed packs found."}
                    </div>
                  )}
                  <div className="settings-actions">
                    <button
                      type="button"
                      className="secondary-button"
                      onClick={() => void buildAndInstallEmotePack()}
                      disabled={emoteBuildBusy}
                    >
                      {emoteBuildBusy ? "Converting..." : "Build & install emote pack"}
                    </button>
                  </div>
                  {emoteBuildMessage && (
                    <p className="section-note">{emoteBuildMessage}</p>
                  )}
                  {emoteBuildError && (
                    <p className="inline-error">{emoteBuildError}</p>
                  )}
                </article>
              </div>
            </div>
          </section>
        )}
      </main>
    </div>
  );
}
