/* Runs inside the editor: opens files and looks at what the editor then knows. See run.sh. */
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vscode = require("vscode");

const files = vscode.workspace.workspaceFolders[0].uri.fsPath;
const uri = (name) => vscode.Uri.file(path.join(files, name));
const errors = (name) => vscode.languages.getDiagnostics(uri(name));

async function until(what, test) {
  for (const end = Date.now() + 30_000; Date.now() < end; await new Promise((r) => setTimeout(r, 50))) {
    const got = await test();
    if (got) return got;
  }
  throw new Error(`waited in vain for ${what}`);
}
/* Commands go to what has the keyboard, which can be another panel. */
async function show(document) {
  const editor = await vscode.window.showTextDocument(document);
  await vscode.commands.executeCommand("workbench.action.focusActiveEditorGroup");
  return editor;
}
const at = (document, text) => document.positionAt(document.getText().indexOf(text));

const tests = {
  async "knows the language"() {
    const document = await vscode.workspace.openTextDocument(uri("shapes.xo"));
    await show(document);
    assert.equal(document.languageId, "axon");
    const editor = vscode.window.activeTextEditor;
    assert.equal(editor.options.tabSize, 2);
    assert.equal(editor.options.insertSpaces, true);
  },
  async "shows a type and the comment above"() {
    const document = await vscode.workspace.openTextDocument(uri("shapes.xo"));
    const text = await until("a type", async () => {
      const got = await vscode.commands.executeCommand("vscode.executeHoverProvider", document.uri, at(document, "of(room"));
      return got.flatMap((h) => h.contents.map((c) => c.value ?? c)).join("\n");
    });
    assert.match(text, /i64/);
    assert.match(text, /What a floor measures/);
  },
  async "goes to a definition in another file"() {
    const document = await vscode.workspace.openTextDocument(uri("shapes.xo"));
    const [to] = await vscode.commands.executeCommand("vscode.executeDefinitionProvider", document.uri, at(document, "of(room"));
    assert.equal(path.basename((to.uri ?? to.targetUri).fsPath), "area.xo");
    assert.equal((to.range ?? to.targetSelectionRange).start.line, 3);
  },
  async "shows an error while typing, and takes it away"() {
    const document = await vscode.workspace.openTextDocument(uri("shapes.xo"));
    const editor = await show(document);
    assert.deepEqual(errors("shapes.xo"), []);
    const end = document.lineAt(document.lineCount - 1).range.end;
    await editor.edit((e) => e.insert(end, "io.print(nobody)\n"));
    const [error] = await until("an error", () => errors("shapes.xo").length && errors("shapes.xo"));
    assert.match(error.message, /nobody/);
    assert.equal(document.getText(error.range), "nobody");
    await vscode.commands.executeCommand("undo");
    await until("no error", () => errors("shapes.xo").length === 0);
  },
  async "formats"() {
    const name = path.join(files, "untidy.xo");
    fs.writeFileSync(name, "$ a = [1,2]\n? a.len>1 {\n~ b=1\n}\n");
    const document = await vscode.workspace.openTextDocument(name);
    await show(document);
    await vscode.commands.executeCommand("editor.action.formatDocument");
    assert.equal(document.getText(), "$ a = [1, 2]\n? a.len > 1 {\n  ~ b = 1\n}\n");
    await document.save();
  },
  async "indents after a brace and toggles comments"() {
    const document = await vscode.workspace.openTextDocument({ language: "axon", content: "? 1 > 0 {" });
    const editor = await show(document);
    editor.selection = new vscode.Selection(0, 9, 0, 9);
    await vscode.commands.executeCommand("type", { text: "\n" });
    assert.equal(document.lineAt(1).text, "  ");
    editor.selection = new vscode.Selection(0, 0, 0, 0);
    await vscode.commands.executeCommand("editor.action.commentLine");
    assert.equal(document.lineAt(0).text, "; ? 1 > 0 {");
    await vscode.commands.executeCommand("workbench.action.revertAndCloseActiveEditor");
  },
  async "goes on after a restart, and after a wrong path"() {
    const settings = vscode.workspace.getConfiguration("axon");
    const document = await vscode.workspace.openTextDocument(uri("shapes.xo"));
    const hover = async () => (await vscode.commands.executeCommand("vscode.executeHoverProvider", document.uri, at(document, "room = "))).length;
    await vscode.commands.executeCommand("axon.restart");
    await until("a type after a restart", hover);
    const right = settings.get("path");
    await settings.update("path", "/nowhere/xo", vscode.ConfigurationTarget.Global);
    await until("no type without xo", async () => !(await hover()));
    await settings.update("path", right, vscode.ConfigurationTarget.Global);
    await until("a type again", hover);
  },
};

exports.run = async () => {
  let failed = 0;
  const say = (text) => fs.appendFileSync(process.env.AXON_TEST_LOG, `${text}\n`);
  for (const [name, test] of Object.entries(tests)) {
    try {
      await test();
      say(`  ok   ${name}`);
    } catch (error) {
      failed++;
      say(`FAIL ${name}: ${error.stack}`);
    }
  }
  if (process.env.AXON_TEST_WAIT) {
    const document = await vscode.workspace.openTextDocument(uri("shapes.xo"));
    const editor = await show(document);
    await editor.edit((e) => e.insert(new vscode.Position(document.lineCount, 0), "io.print(nobody)\n"));
    await new Promise((r) => setTimeout(r, Number(process.env.AXON_TEST_WAIT) * 1000));
    await vscode.commands.executeCommand("workbench.action.revertAndCloseActiveEditor");
  }
  if (failed) throw new Error(`${failed} failed`);
};
