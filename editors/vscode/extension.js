/* Starts `xo lsp` for Axon files. The colors come from the grammar and need no code. */
const { execFile } = require("node:child_process");
const { homedir } = require("node:os");
const { promisify } = require("node:util");
const vscode = require("vscode");
const { LanguageClient } = require("vscode-languageclient/node");

let client;
/* Starts and stops wait for each other, as the setting can change during a start. */
let last = Promise.resolve();
const inTurn = (work) => (last = last.then(work, work));

function command() {
  const path = vscode.workspace.getConfiguration("axon").get("path").trim() || "xo";
  return path.startsWith("~/") ? homedir() + path.slice(1) : path;
}

async function complain(text) {
  const install = "How to Install";
  const settings = "Open Settings";
  const choice = await vscode.window.showErrorMessage(text, install, settings);
  if (choice === install) {
    await vscode.env.openExternal(vscode.Uri.parse("https://xo.run"));
  } else if (choice === settings) {
    await vscode.commands.executeCommand("workbench.action.openSettings", "axon.path");
  }
}

async function start() {
  const xo = command();
  try {
    await promisify(execFile)(xo, ["version"], { timeout: 10_000 });
  } catch (error) {
    const why = error.code === "ENOENT" ? "was not found" : `does not work: ${error.message.trim()}`;
    void complain(`Axon: the command '${xo}' ${why}. Without it there are colors, but no errors or types.`);
    return;
  }
  const server = { command: xo, args: ["lsp"] };
  const next = new LanguageClient("axon", "Axon", server, {
    documentSelector: [{ language: "axon", scheme: "file" }],
  });
  try {
    await next.start();
    client = next;
  } catch (error) {
    void complain(`Axon: '${xo} lsp' did not start: ${error.message}`);
  }
}

async function stop() {
  const old = client;
  client = undefined;
  await old?.dispose();
}

const restart = () => inTurn(async () => {
  await stop();
  await start();
});

exports.activate = (context) => {
  context.subscriptions.push(
    vscode.commands.registerCommand("axon.restart", restart),
    vscode.workspace.onDidChangeConfiguration((e) => e.affectsConfiguration("axon.path") && restart()),
  );
  return inTurn(start);
};
exports.deactivate = () => inTurn(stop);
