"""db7 JIT debugging helpers for gdb.

Load with:  source tools/db7_gdb.py   (or a setupCommands entry in launch.json)
In VS Code (cppdbg), type the commands in the Debug Console with -exec, e.g. `-exec db7-id`.

Breakpoints in the past (work everywhere, including WSL):
  db7-break-origin [ID] [--frame N]
                          Mark the instruction on the current .ll line (or ID). On the next
                          run, the program stops in your code, in frame #0 of db7-where (e.g.
                          CodeBuilder::FAdd), right after its call into LLVM returns.
                          --frame N stops in frame #N of db7-where instead.
                          Then restart (VS Code: Ctrl+Shift+F5; plain gdb: db7-rerun).
  db7-origins             List the marks.
  db7-clear-origins [ID]  Remove one mark, or all of them.
  db7-rerun               Restart the program now (plain gdb; in VS Code use Restart).

Looking around:
  db7-id                  The ID of the instruction on the current .ll line.
  db7-where [ID] [--all]  Your call stack when that instruction was emitted, numbered #0
                          (innermost) outwards. Instant, no rerun. --all also shows LLVM,
                          std:: and the debugger's own frames.
  db7-gen                 Select the code generator's own frame (skips LLVM, CodeBuilder...).

Real time travel (needs rr, so not on WSL2):
  db7-origin [ID]         Under rr: go back to where the instruction was emitted.
"""

import os
import re

import gdb

# Frames that are not your code: LLVM, the standard library, libc, and the debugger's own
# hooks (TagInstruction, the IRBuilder callback lambda in CodeBuilder's constructor, ...).
# Everything else counts as your code, CodeBuilder and Value<T> operators included.
_PLUMBING = re.compile(
    r"^(db7_emitted|raise|gsignal|__pthread_kill|pthread_kill|__GI_|"
    r"llvm::|std::|"
    r"db7::execution::TagInstruction|db7::execution::CodeBuilder::CodeBuilder\(|"
    r"\(anonymous namespace\)::RecordOrigin|backtrace|__libc_start)"
)


# Shared libraries that are never your code. Frames inside them are skipped by name or not,
# because some of their functions have no symbol at all (libLLVM's internal ones, for one).
_SYSTEM_LIBS = re.compile(
    r"/(libLLVM[^/]*|libstdc\+\+[^/]*|libc[.-][^/]*|libgcc_s[^/]*|libm[.-][^/]*|"
    r"ld-linux[^/]*|libpthread[^/]*)$"
)


def _is_plumbing(pc, name):
    """True for frames that are not your code."""
    if not name or _PLUMBING.match(name):
        return True
    try:
        lib = gdb.solib_name(pc)
    except gdb.error:
        lib = None
    return bool(lib and _SYSTEM_LIBS.search(lib))


# ------------------------------------------------------------------ helpers
def _id_on_current_line():
    sal = gdb.selected_frame().find_sal()
    if sal.symtab is None:
        raise gdb.GdbError("no source line here: select a frame in the .ll file, or pass an ID")
    path = sal.symtab.fullname()
    try:
        with open(path) as f:
            line = f.readlines()[sal.line - 1]
    except (OSError, IndexError) as e:
        raise gdb.GdbError(f"cannot read {path}:{sal.line}: {e}")
    m = re.search(r";\s*id=(\d+)", line)
    if not m:
        raise gdb.GdbError(f"no instruction id on {path}:{sal.line}")
    return int(m.group(1))


def _id_from_arg(arg):
    arg = arg.strip()
    return int(arg) if arg else _id_on_current_line()


def _generator_frame():
    """(frame, level) of the innermost frame that is your code."""
    frame, level = gdb.newest_frame(), 0
    while frame is not None and _is_plumbing(frame.pc(), frame.name()):
        frame, level = frame.older(), level + 1
    return frame, level


def _select_generator_frame():
    frame, _ = _generator_frame()
    if frame is None:
        raise gdb.GdbError("no code generator frame found")
    frame.select()
    gdb.execute("frame")


def _break_file():
    """Absolute path of the marks file: as the program computed it, else ./.jit/break_on_ids."""
    try:
        return gdb.parse_and_eval("(const char *)db7_break_file").string()
    except gdb.error:
        pass
    return os.path.join(os.getcwd(), ".jit", "break_on_ids")


# Marks file, one mark per line:  ID [LOCATION [@ FILE:LINE]]
#   LOCATION   where gdb breaks, as *'function'+offset (missing: the program stops itself)
#   FILE:LINE  the same place as a source line, for the editor's gutter marker (VS Code
#              extension); gdb does not need it.
def _read_marks(path):
    """[(id, location or None, 'file:line' or None)] from the marks file."""
    marks = []
    try:
        with open(path) as f:
            for line in f:
                parts = line.strip().split(maxsplit=1)
                if not parts or not parts[0].isdigit():
                    continue
                rest = parts[1] if len(parts) > 1 else ""
                loc, _, where = rest.rpartition(" @ ") if " @ " in rest else (rest, "", "")
                marks.append((int(parts[0]), loc.strip() or None, where.strip() or None))
    except OSError:
        pass
    return marks


def _write_marks(path, marks):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        for iid, loc, where in marks:
            line = str(iid)
            if loc:
                line += f" {loc}"
                if where:
                    line += f" @ {where}"
            f.write(line + "\n")


def _origin_pcs(iid):
    """Return addresses saved when instruction `iid` was emitted, innermost first."""
    try:
        count = int(gdb.parse_and_eval("(unsigned long long)db7_origin_count"))
        base = gdb.parse_and_eval("(void **)db7_origin_frames")
    except gdb.error as e:
        raise gdb.GdbError(f"no emission call stacks in this process ({e})")
    if iid >= count or int(base) == 0:
        raise gdb.GdbError(
            f"no call stack recorded for instruction {iid} "
            "(was CodeBuilder::TrackInstructionIds on when it was emitted?)")
    try:
        per_id = int(gdb.parse_and_eval("(unsigned long long)db7_origin_frames_per_id"))
    except gdb.error:
        per_id = 32  # kOriginFrames; builds where the symbol was dropped
    pcs = []
    for k in range(per_id):
        pc = int(base[iid * per_id + k])
        if pc == 0:
            break
        pcs.append(pc)
    return pcs


def _function_name(pc):
    """The function containing pc, or None if it has no symbol."""
    try:
        block = gdb.block_for_pc(pc)
        while block is not None and block.function is None:
            block = block.superblock
        if block is not None:
            return block.function.print_name
    except RuntimeError:
        pass
    text = gdb.execute(f"info symbol {pc:#x}", to_string=True).strip()
    if text.startswith("No symbol"):
        return None
    return re.sub(r" \+ \d+$", "", text.split(" in section")[0].strip())


def _describe_pc(pc):
    """(function name or None, 'file:line') for a return address; the call is just before it."""
    name = _function_name(pc - 1)
    sal = gdb.find_pc_line(pc - 1)
    where = f"{sal.symtab.fullname()}:{sal.line}" if sal.symtab else f"{pc:#x}"
    return name, where


def _own_frames(iid):
    """[(return address, function, file:line)] of your code that led to instruction iid,
    innermost first: the same frames, in the same order, that db7-where numbers #0, #1, ..."""
    frames = []
    for pc in _origin_pcs(iid):
        name, where = _describe_pc(pc)
        if _is_plumbing(pc, name):
            continue
        frames.append((pc, name, where))
        if name in ("main", "main()") or name.startswith("main("):
            break
    return frames


def _generator_return(iid, frame_index=0):
    """(return address, function, file:line) of frame #frame_index of db7-where."""
    frames = _own_frames(iid)
    if frame_index >= len(frames):
        if frames:
            raise gdb.GdbError(f"--frame {frame_index}: db7-where {iid} has only "
                               f"#0..#{len(frames) - 1}")
        return None
    return frames[frame_index]


def _location_spec(pc):
    """A location gdb can resolve in every run: *'function' + offset (immune to relocation)."""
    text = gdb.execute(f"info symbol {pc:#x}", to_string=True).strip()
    m = re.match(r"(.+?)(?: \+ (\d+))? in section", text)
    if not m:
        return None
    return f"*'{m.group(1)}'+{m.group(2) or 0}"


# ------------------------------------------------------------------ breakpoints in the past
class _OriginBreakpoint(gdb.Breakpoint):
    """Sits right after a call in the code generator; stops once per run, the first time it is
    reached after instruction `iid` has been emitted, i.e. on return from the emitting call."""

    def __init__(self, iid, location):
        super().__init__(location, internal=True)
        self.iid = iid
        self.fired = False

    def stop(self):
        if self.fired:
            return False
        try:
            last = int(gdb.parse_and_eval("(unsigned long long)db7_last_emitted_id"))
        except gdb.error:
            return False
        if last < self.iid:
            return False
        self.fired = True
        return True


_origin_bps = {}  # id -> _OriginBreakpoint


def _install(iid, location):
    if iid in _origin_bps:
        return
    try:
        _origin_bps[iid] = _OriginBreakpoint(iid, location)
    except gdb.error as e:
        print(f"[db7] cannot set mark {iid} at {location} ({e}); the code may have changed, "
              f"see db7-clear-origins")


def _install_marks_from_file():
    for iid, loc, _ in _read_marks(_break_file()):
        if loc:
            _install(iid, loc)


def _uninstall(iid=None):
    for k in list(_origin_bps):
        if iid is None or k == iid:
            bp = _origin_bps.pop(k)
            if bp.is_valid():
                bp.delete()


def _reset_fired(_event=None):
    for bp in _origin_bps.values():
        bp.fired = False


class Db7BreakOrigin(gdb.Command):
    """db7-break-origin [ID] [--frame N]: next run, stop in your code where this was emitted.

    Stops in frame #0 of `db7-where` (the innermost function of your code on the way to the
    instruction, e.g. CodeBuilder::FAdd), right after its call into LLVM returns. --frame N
    stops in frame #N instead (e.g. the operator or expression compiler further out)."""

    def __init__(self):
        super().__init__("db7-break-origin", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        args = arg.split()
        frame_index = 0
        if "--frame" in args:
            k = args.index("--frame")
            try:
                frame_index = int(args[k + 1])
            except (IndexError, ValueError):
                raise gdb.GdbError("usage: db7-break-origin [ID] [--frame N]")
            del args[k:k + 2]
        iid = _id_from_arg(" ".join(args))
        target = _generator_return(iid, frame_index)
        location = _location_spec(target[0]) if target else None
        path = _break_file()
        where = target[2] if target and location else None
        marks = [m for m in _read_marks(path) if m[0] != iid] + [(iid, location, where)]
        _write_marks(path, marks)
        if location:
            _uninstall(iid)
            _install(iid, location)
            print(f"[db7] marked instruction {iid}: next run stops in {target[1]}")
            print(f"[db7]   at {target[2]}, right after the call that leads to it returns.")
        else:
            print(f"[db7] marked instruction {iid}: next run stops where it is emitted")
            print("[db7]   (no code generator frame found; it will stop inside db7_emitted).")
        print("[db7] Restart (VS Code: Ctrl+Shift+F5, gdb: db7-rerun).")


class Db7Origins(gdb.Command):
    """db7-origins: list the marks."""

    def __init__(self):
        super().__init__("db7-origins", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        path = _break_file()
        marks = _read_marks(path)
        if not marks:
            print(f"[db7] no marks ({path})")
        for iid, loc, where in marks:
            if loc:
                print(f"[db7] {iid}: stops in {where or loc}")
            else:
                print(f"[db7] {iid}: stops inside db7_emitted")


class Db7ClearOrigins(gdb.Command):
    """db7-clear-origins [ID]: remove one mark, or all marks."""

    def __init__(self):
        super().__init__("db7-clear-origins", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        path = _break_file()
        if arg.strip():
            iid = int(arg)
            _write_marks(path, [m for m in _read_marks(path) if m[0] != iid])
            _uninstall(iid)
            print(f"[db7] removed mark {iid}")
        else:
            _write_marks(path, [])
            _uninstall()
            print("[db7] removed all marks")


class Db7Rerun(gdb.Command):
    """db7-rerun: restart the program now (plain gdb; in VS Code use the Restart button)."""

    def __init__(self):
        super().__init__("db7-rerun", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        _reset_fired()
        gdb.execute("set confirm off")
        gdb.execute("run")


def _on_stop(event):
    # Stopped at a mark in the code generator.
    for bp in getattr(event, "breakpoints", []) or []:
        if isinstance(bp, _OriginBreakpoint):
            print(f"[db7] instruction {bp.iid} was just emitted by the call on this line.")
            return
    # Stopped inside db7_emitted (marks without a location, DB7_JIT_BREAK_ON_ID).
    try:
        top = gdb.newest_frame()
        if top.name() != "db7_emitted":
            return
        iid = int(top.read_var("id"))
        frame, level = _generator_frame()
    except (gdb.error, RuntimeError, ValueError):
        return
    if frame is None:
        return
    sal = frame.find_sal()
    where = f"{sal.symtab.fullname()}:{sal.line}" if sal.symtab else "?"
    print(f"[db7] instruction {iid} is being emitted right now.")
    print(f"[db7] code generator: frame #{level} {frame.name()} at {where}")
    print("[db7] (VS Code: click that frame in the Call Stack panel to see its variables)")
    frame.select()


gdb.events.stop.connect(_on_stop)
gdb.events.exited.connect(_reset_fired)
# Each new debug session (VS Code Restart starts one) sets the marks up again from the file,
# as soon as the program's symbols are loaded.
gdb.events.new_objfile.connect(lambda _event: _install_marks_from_file())
if gdb.current_progspace().filename:
    _install_marks_from_file()


# ------------------------------------------------------------------ looking around
class Db7Id(gdb.Command):
    """db7-id: the ID of the JIT instruction on the current .ll line."""

    def __init__(self):
        super().__init__("db7-id", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        print(_id_on_current_line())


class Db7Where(gdb.Command):
    """db7-where [ID] [--all]: the code generator's call stack when it emitted instruction ID."""

    def __init__(self):
        super().__init__("db7-where", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        args = arg.split()
        show_all = "--all" in args
        ids = [a for a in args if a != "--all"]
        iid = int(ids[0]) if ids else _id_on_current_line()
        print(f"instruction {iid} was emitted at:")
        if show_all:
            for k, pc in enumerate(_origin_pcs(iid)):
                name, where = _describe_pc(pc)
                lib = gdb.solib_name(pc)
                label = name or f"?? in {os.path.basename(lib) if lib else 'unknown code'}"
                print(f"  [{k}] {label}\n        at {where}")
            return
        for k, (_, name, where) in enumerate(_own_frames(iid)):
            print(f"  #{k:<2} {name}\n        at {where}")


class Db7Gen(gdb.Command):
    """db7-gen: select the innermost frame of the code generator itself."""

    def __init__(self):
        super().__init__("db7-gen", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        _select_generator_frame()


# ------------------------------------------------------------------ real time travel (rr)
class Db7Origin(gdb.Command):
    """db7-origin [ID]: under rr, go back to where the code generator emitted instruction ID."""

    def __init__(self):
        super().__init__("db7-origin", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        iid = _id_from_arg(arg)
        bp = gdb.Breakpoint("db7_emitted", internal=True)
        bp.condition = f"id == {iid}"
        try:
            gdb.execute("reverse-continue")
        finally:
            if bp.is_valid():
                bp.delete()
        if gdb.selected_frame().name() != "db7_emitted":
            raise gdb.GdbError(f"instruction {iid} was not emitted earlier in this recording")
        _select_generator_frame()


for _cmd in (Db7BreakOrigin, Db7Origins, Db7ClearOrigins, Db7Rerun,
             Db7Id, Db7Where, Db7Gen, Db7Origin):
    _cmd()