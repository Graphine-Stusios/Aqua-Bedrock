const { spawnSync } = require("node:child_process");
const path = require("node:path");

if (process.platform !== "win32") {
  throw new Error("The Aqua companion overlay native target is Windows-only.");
}

const root = path.resolve(__dirname, "..");
const buildDirectory = path.join(root, "native", "build-overlay");
const configuration = process.argv[2] === "Release" ? "Release" : "Debug";

function run(command, args) {
  const result = spawnSync(command, args, {
    cwd: root,
    stdio: "inherit",
    windowsHide: true,
  });
  if (result.error) throw result.error;
  if (result.status !== 0) {
    throw new Error(`${command} exited with status ${result.status ?? "unknown"}.`);
  }
}

run("cmake", [
  "-S",
  path.join(root, "native"),
  "-B",
  buildDirectory,
  "-DBUILD_TESTING=ON",
]);
run("cmake", [
  "--build",
  buildDirectory,
  "--config",
  configuration,
  "--target",
  "aqua_ui_harness",
  "aqua_bedrock_hook",
  "aqua_injector",
]);
