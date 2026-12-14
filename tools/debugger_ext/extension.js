// db7 JIT debugging: buttons for the gdb commands defined in tools/db7_gdb.py.
// Each button sends "-exec <command>" to the running debug session, exactly what typing it
// in the Debug Console does. The instruction ID comes from the `; id=N` comment on the line
// under the cursor, so any line of the .ll file works, not only the one you are stopped on.
const vscode = require('vscode');
const path = require('path');

function instructionIdAtCursor() {
  const editor = vscode.window.activeTextEditor;
  if (!editor) throw new Error('No editor is active.');
  const line = editor.document.lineAt(editor.selection.active.line).text;
  const m = /;\s*id=(\d+)/.exec(line);
  if (!m) throw new Error('This line has no "; id=N" comment. Put the cursor on an instruction line.');
  return Number(m[1]);
}

function session() {
  const s = vscode.debug.activeDebugSession;
  if (!s) throw new Error('No debug session is running.');
  return s;
}

// Runs a gdb command and prints its output in the Debug Console.
// When you type in the Debug Console, VS Code prints the reply; a request sent from an
// extension gets the reply back instead, so it has to be printed here.
async function gdb(command) {
  const reply = await session().customRequest('evaluate', {
    expression: `-exec ${command}`,
    context: 'repl',
  });
  const text = typeof reply?.result === 'string' ? reply.result.replace(/\s+$/, '') : '';
  if (text) vscode.debug.activeDebugConsole.appendLine(text);
  return text;
}

async function showConsole() {
  await vscode.commands.executeCommand('workbench.debug.action.focusRepl');
}

async function restart() {
  await vscode.commands.executeCommand('workbench.action.debug.restart');
}

function marksFile() {
  const folder = vscode.workspace.workspaceFolders?.[0];
  if (!folder) return undefined;
  const dir = vscode.workspace.getConfiguration('db7').get('jitDebugDir', '.jit');
  return vscode.Uri.file(path.resolve(folder.uri.fsPath, dir, 'break_on_ids'));
}

// ---------------------------------------------------------------- gutter markers
// A yellow dot on every marked instruction in the .ll files, and on the line of your code
// generator where the next run will stop for it. Marks come from the marks file that the gdb
// commands write (one per line: ID [LOCATION [@ FILE:LINE]]), so marks made by typing
// -exec db7-break-origin show up too.
let markDecoration;

async function readMarks() {
  const file = marksFile();
  if (!file) return [];
  let text;
  try {
    text = Buffer.from(await vscode.workspace.fs.readFile(file)).toString('utf8');
  } catch {
    return []; // no marks file yet
  }
  const marks = [];
  for (const raw of text.split('\n')) {
    const m = /^(\d+)(?:\s+(.*))?$/.exec(raw.trim());
    if (!m) continue;
    const rest = m[2] ?? '';
    const at = rest.lastIndexOf(' @ ');
    const where = at >= 0 ? rest.slice(at + 3).trim() : '';
    const colon = where.lastIndexOf(':');
    marks.push({
      id: Number(m[1]),
      file: colon > 0 ? where.slice(0, colon) : undefined,
      line: colon > 0 ? Number(where.slice(colon + 1)) : undefined,
    });
  }
  return marks;
}

async function refreshMarkers() {
  const marks = await readMarks();
  const byId = new Map(marks.map((m) => [m.id, m]));
  for (const editor of vscode.window.visibleTextEditors) {
    const doc = editor.document;
    const ranges = [];
    if (doc.fileName.endsWith('.ll')) {
      for (let i = 0; i < doc.lineCount; i++) {
        const m = /;\s*id=(\d+)/.exec(doc.lineAt(i).text);
        const mark = m && byId.get(Number(m[1]));
        if (!mark) continue;
        const where = mark.file ? `${path.basename(mark.file)}:${mark.line}` : 'db7_emitted';
        ranges.push({
          range: doc.lineAt(i).range,
          hoverMessage: `db7: marked. The next run stops where instruction ${mark.id} is generated (${where}).`,
        });
      }
    }
    for (const mark of marks) {
      if (!mark.file || mark.file !== doc.fileName) continue;
      if (mark.line < 1 || mark.line > doc.lineCount) continue;
      ranges.push({
        range: doc.lineAt(mark.line - 1).range,
        hoverMessage: `db7: the next run stops here, right after instruction ${mark.id} is generated.`,
      });
    }
    editor.setDecorations(markDecoration, ranges);
  }
  lensChanged.fire();
}

// Removes a mark. With a paused debug session, through gdb (which also drops its breakpoint
// for it right away); otherwise by editing the marks file, which gdb reads at the next start.
async function removeMark(id) {
  if (vscode.debug.activeDebugSession) {
    try {
      await gdb(`db7-clear-origins ${id}`);
      return;
    } catch {
      // program running or gdb busy: edit the file instead
    }
  }
  const file = marksFile();
  if (!file) throw new Error('No workspace folder is open.');
  let text = '';
  try {
    text = Buffer.from(await vscode.workspace.fs.readFile(file)).toString('utf8');
  } catch {
    return; // no marks file: nothing to remove
  }
  const kept = text.split('\n').filter((l) => l.trim() && !new RegExp(`^${id}(\\s|$)`).test(l.trim()));
  await vscode.workspace.fs.writeFile(file, Buffer.from(kept.map((l) => l + '\n').join('')));
}

// Marks on the cursor's line: in a .ll file the instruction's own mark, in a source file the
// marks that stop on that line.
async function marksOnCursorLine() {
  const editor = vscode.window.activeTextEditor;
  if (!editor) throw new Error('No editor is active.');
  const doc = editor.document;
  const lineNo = editor.selection.active.line;
  const marks = await readMarks();
  if (doc.fileName.endsWith('.ll')) {
    const m = /;\s*id=(\d+)/.exec(doc.lineAt(lineNo).text);
    return { id: m ? Number(m[1]) : undefined, marks: m ? marks.filter((k) => k.id === Number(m[1])) : [] };
  }
  return { id: undefined, marks: marks.filter((k) => k.file === doc.fileName && k.line === lineNo + 1) };
}

// "remove" links above marked lines (code lenses are the clickable lines VS Code shows above
// code); the gutter dot itself cannot receive clicks.
const lensChanged = new vscode.EventEmitter();
const lensProvider = {
  onDidChangeCodeLenses: lensChanged.event,
  async provideCodeLenses(doc) {
    const marks = await readMarks();
    if (!marks.length) return [];
    const lenses = [];
    const lens = (lineNo, title, id) =>
      lenses.push(new vscode.CodeLens(doc.lineAt(lineNo).range, {
        title, command: 'db7.removeMark', arguments: [id], tooltip: 'Remove this db7 mark',
      }));
    if (doc.fileName.endsWith('.ll')) {
      const ids = new Set(marks.map((m) => m.id));
      for (let i = 0; i < doc.lineCount; i++) {
        const m = /;\s*id=(\d+)/.exec(doc.lineAt(i).text);
        if (m && ids.has(Number(m[1])))
          lens(i, `● db7: next run stops where instruction ${m[1]} is generated · remove`, Number(m[1]));
      }
    }
    for (const mark of marks) {
      if (mark.file === doc.fileName && mark.line >= 1 && mark.line <= doc.lineCount)
        lens(mark.line - 1, `● db7: next run stops here for instruction ${mark.id} · remove`, mark.id);
    }
    return lenses;
  },
};

function command(fn) {
  return async (...args) => {
    try {
      await fn(...args);
    } catch (e) {
      vscode.window.showErrorMessage(`db7: ${e.message ?? e}`);
    }
    await refreshMarkers();
  };
}

function activate(context) {
  const register = (name, fn) =>
    context.subscriptions.push(vscode.commands.registerCommand(name, command(fn)));

  markDecoration = vscode.window.createTextEditorDecorationType({
    gutterIconPath: context.asAbsolutePath(path.join('media', 'mark.svg')),
    gutterIconSize: 'auto', // natural 16x16 size, like the breakpoint dot: no scaling, no blur
    overviewRulerColor: '#FFCC00',
    overviewRulerLane: vscode.OverviewRulerLane.Left,
  });
  context.subscriptions.push(markDecoration);

  // Redraw when the marks file changes (also when marked from the Debug Console), when
  // editors open or switch, and when a .ll file is rewritten by the next run.
  const folder = vscode.workspace.workspaceFolders?.[0];
  if (folder) {
    const dir = vscode.workspace.getConfiguration('db7').get('jitDebugDir', '.jit');
    const watcher = vscode.workspace.createFileSystemWatcher(
      new vscode.RelativePattern(folder, `${dir}/break_on_ids`));
    watcher.onDidChange(refreshMarkers);
    watcher.onDidCreate(refreshMarkers);
    watcher.onDidDelete(refreshMarkers);
    context.subscriptions.push(watcher);
  }
  context.subscriptions.push(
    vscode.window.onDidChangeVisibleTextEditors(refreshMarkers),
    vscode.workspace.onDidChangeTextDocument((e) => {
      if (e.document.fileName.endsWith('.ll')) refreshMarkers();
    }),
  );
  context.subscriptions.push(
    vscode.languages.registerCodeLensProvider({ scheme: 'file' }, lensProvider));
  refreshMarkers();

  register('db7.removeMark', async (id) => {
    if (typeof id !== 'number') {
      const here = await marksOnCursorLine();
      if (!here.marks.length) throw new Error('No db7 mark on this line.');
      for (const m of here.marks) await removeMark(m.id);
      return;
    }
    await removeMark(id);
  });

  // Like F9 for breakpoints: removes the mark(s) on this line, or marks the instruction.
  register('db7.toggleMark', async () => {
    const here = await marksOnCursorLine();
    if (here.marks.length) {
      for (const m of here.marks) await removeMark(m.id);
      return;
    }
    if (here.id === undefined)
      throw new Error('Nothing to toggle here: put the cursor on a .ll instruction or a marked line.');
    await gdb(`db7-break-origin ${here.id}`);
  });

  // Mark the instruction under the cursor and restart: the next run stops in your code
  // generator, right after the call that emitted it.
  register('db7.goToOrigin', async () => {
    const id = instructionIdAtCursor();
    await gdb(`db7-break-origin ${id}`);
    await restart();
  });

  // Same, but first shows the call stack (db7-where) and asks which frame to stop in.
  register('db7.goToOriginFrame', async () => {
    const id = instructionIdAtCursor();
    await gdb(`db7-where ${id}`);
    await showConsole();
    const answer = await vscode.window.showInputBox({
      title: `Stop where instruction ${id} is generated`,
      prompt: 'Frame number from the list in the Debug Console (#0 = innermost, e.g. CodeBuilder)',
      value: '0',
      validateInput: (v) => (/^\d+$/.test(v.trim()) ? undefined : 'Enter a frame number'),
    });
    if (answer === undefined) return;
    await gdb(`db7-break-origin ${id} --frame ${answer.trim()}`);
    await restart();
  });

  // Mark without restarting, e.g. to collect several marks first.
  register('db7.mark', async () => {
    const id = instructionIdAtCursor();
    await gdb(`db7-break-origin ${id}`);
    await showConsole();
  });

  register('db7.where', async () => {
    const id = instructionIdAtCursor();
    await gdb(`db7-where ${id}`);
    await showConsole();
  });

  register('db7.listMarks', async () => {
    await gdb('db7-origins');
    await showConsole();
  });

  // With a debug session: removes the marks and gdb's breakpoints for them.
  // Without one: just deletes the marks file.
  register('db7.clearMarks', async () => {
    if (vscode.debug.activeDebugSession) {
      await gdb('db7-clear-origins');
      await showConsole();
      return;
    }
    const file = marksFile();
    if (!file) throw new Error('No workspace folder is open.');
    try {
      await vscode.workspace.fs.delete(file);
    } catch {
      // no marks file: nothing to clear
    }
    vscode.window.showInformationMessage('db7: all marks cleared.');
  });
}

function deactivate() { }

module.exports = { activate, deactivate };
