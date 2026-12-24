// Signals and traps: the trap and kill builtins, trap actions, and the
// delivery of signals to virtual processes
//
// Signal numbers and names are Linux x86-64's on every platform. Every
// virtual process (the shell, a synchronous subshell, a fiber vproc)
// has a Sigproc holding its pending signals, registered in its Sched
// by BASHPID so that kill finds it. Signals for the process itself
// (kill $$, or real ones from os_sigpending) go to the outermost
// level, which takes them only once it runs again, as a parent bash
// takes a signal once its foreground child is done. Pending signals
// are acted on at safe points (checksigs): after each simple command,
// between commands, after subshells and pipelines. A signal for a
// level blocked in a read or wait builtin interrupts it; one that
// will kill a level interrupts any pipe or OS wait.
//
// The trap table lives in the store, NTRAP entries: an action with
// null data is the default, an empty one ignores the signal. A
// subshell gets a table of its own with the caught signals reset and
// the ignored ones kept, while trap without arguments goes on listing
// its parent's table (Shell.shown) until the subshell changes one.
//
// This is free and unencumbered software released into the public domain.

// The names of signals 1-31; 32 and 33 have none, 34-64 are RTMIN+n
// and RTMAX-n.
static Str signames[32] = {
    "EXIT", "HUP", "INT", "QUIT", "ILL", "TRAP", "ABRT", "BUS", "FPE",
    "KILL", "USR1", "SEGV", "USR2", "PIPE", "ALRM", "TERM", "STKFLT",
    "CHLD", "CONT", "STOP", "TSTP", "TTIN", "TTOU", "URG", "XCPU", "XFSZ",
    "VTALRM", "PROF", "WINCH", "IO", "PWR", "SYS",
};

// glibc's strsignal text, for reports of deaths by signal.
static Str sigdescs[32] = {
    "Unknown signal 0", "Hangup", "Interrupt", "Quit",
    "Illegal instruction", "Trace/breakpoint trap", "Aborted",
    "Bus error", "Floating point exception", "Killed",
    "User defined signal 1", "Segmentation fault", "User defined signal 2",
    "Broken pipe", "Alarm clock", "Terminated", "Stack fault",
    "Child exited", "Continued", "Stopped (signal)", "Stopped",
    "Stopped (tty input)", "Stopped (tty output)", "Urgent I/O condition",
    "CPU time limit exceeded", "File size limit exceeded",
    "Virtual timer expired", "Profiling timer expired", "Window changed",
    "I/O possible", "Power failure", "Bad system call",
};

static u64 sigbit(i32 sig)
{
    return (u64)1 << (sig-1);
}

// Signals whose default action does nothing here: ignored by default,
// and the stop signals, since stopping is not modelled.
static b32 sigharmless(i32 sig)
{
    switch (sig) {
    case 17: case 18: case 19: case 20: case 21: case 22: case 23: case 28:
        return 1;
    }
    return 0;
}

// A trap table index's name as trap -p prints it: SIGHUP, SIGRTMIN+1,
// EXIT, DEBUG. Empty for 32 and 33.
static Str trapname(Arena *a, i32 idx, b32 prefix)
{
    if (idx == TRAP_EXIT)   return "EXIT";
    if (idx == TRAP_DEBUG)  return "DEBUG";
    if (idx == TRAP_ERR)    return "ERR";
    if (idx == TRAP_RETURN) return "RETURN";
    Str name = {};
    if (idx < 32) {
        name = signames[idx];
    } else if (idx == 34) {
        name = "RTMIN";
    } else if (idx == 64) {
        name = "RTMAX";
    } else if (idx>34 && idx<50) {
        name = concat(a, "RTMIN+", fmti64(a, idx-34));
    } else if (idx>=50 && idx<64) {
        name = concat(a, "RTMAX-", fmti64(a, 64-idx));
    } else {
        return {};
    }
    return prefix ? concat(a, "SIG", name) : name;
}

static b32 strcaseeq(Str a, Str b)
{
    if (a.len != b.len) return 0;
    for (iz i = 0; i < a.len; i++) {
        if (lowercase(a[i]) != lowercase(b[i])) return 0;
    }
    return 1;
}

// Parse a signal spec: a number, or a name in any case with or without
// SIG. With pseudo, also EXIT, DEBUG, ERR and RETURN; EXIT and 0 are
// always accepted. Returns the trap table index, or -1.
static i32 parsesig(Str s, b32 pseudo)
{
    if (s.len && digit(s[0])) {
        i32 n = 0;
        for (iz i = 0; i < s.len; i++) {
            if (!digit(s[i]) || n>NSIGNAL) return -1;
            n = n*10 + (s[i] - '0');
        }
        return n<NSIGNAL ? n : -1;
    }
    if (strcaseeq(s, "EXIT")) return TRAP_EXIT;
    if (pseudo) {
        if (strcaseeq(s, "DEBUG"))  return TRAP_DEBUG;
        if (strcaseeq(s, "ERR"))    return TRAP_ERR;
        if (strcaseeq(s, "RETURN")) return TRAP_RETURN;
    }
    if (s.len>3 && strcaseeq(takehead(s, 3), "SIG")) s = cuthead(s, 3);
    for (i32 i = 1; i < 32; i++) {
        if (strcaseeq(s, signames[i])) return i;
    }
    if (s.len>=5 && (strcaseeq(takehead(s, 5), "RTMIN") || strcaseeq(takehead(s, 5), "RTMAX"))) {
        b32 max  = lowercase(s[4]) == 'x';
        Str rest = cuthead(s, 5);
        if (!rest.len) return max ? 64 : 34;
        if (rest[0] != (max ? '-' : '+') || rest.len==1) return -1;
        i32 n = 0;
        for (iz i = 1; i < rest.len; i++) {
            if (!digit(rest[i]) || n>NSIGNAL) return -1;
            n = n*10 + (rest[i] - '0');
        }
        i32 sig = max ? 64-n : 34+n;
        return sig>=34 && sig<=64 ? sig : -1;
    }
    return -1;
}


// The trap table

static b32 trapset(Shell *sh, i32 idx)  // an action, not ignored or default
{
    return sh->traps && sh->traps[idx].len;
}

static b32 trapignored(Shell *sh, i32 sig)
{
    if (sig>0 && sig<NSIGNAL && (sh->hardign & sigbit(sig))) return 1;
    if (sh->traps && sh->traps[sig].data) return !sh->traps[sig].len;
    return sig>0 && sig<NSIGNAL && (sh->asyncign & sigbit(sig));
}

static b32 shelltop(Shell *);
static b32 interactivetop(Shell *);

// The signals an EXIT trap runs first for: those whose default action
// ends the process, but PROF, a profiler's, as bash.
static b32 sigkills(i32 sig)
{
    switch (sig) {
    case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 8:
    case 10: case 11: case 12: case 14: case 15: case 24: case 25:
    case 26: case 31:
        return 1;
    }
    return 0;
}

// How the process should handle a real signal, per the table of its
// outermost level (the shell, or a background job in its process): caught when trapped, or when an EXIT trap should run first.
static void updatesigmode(Shell *sh, i32 sig)
{
    if (sh->subshell!=sh->procbase || sig<=0 || sig>=NSIGNAL) return;
    i32 mode = SIGM_DEFAULT;
    b32 hup  = 0;  // dies of it even while it waits
    if (trapignored(sh, sig)) {
        mode = SIGM_IGNORE;
    } else if (trapset(sh, sig)) {
        mode = SIGM_CATCH;
    } else if ((sig==2 || sig==3) && shelltop(sh)) {
        // acted on here, not by its programs: QUIT ignored (signoop),
        // INT perhaps only noted while a foreground child runs
        mode = SIGM_CATCH;
    } else if (interactivetop(sh) && sig==15) {
        mode = SIGM_CATCH;  // acted on here (signoop)
    } else if (interactivetop(sh) && sig==1) {
        mode = SIGM_CATCH;  // history and jobs first (sigdie)
        hup  = 1;
    } else if (interactivetop(sh) && sh->shellpgid && sig>=20 && sig<=22) {
        mode = SIGM_IGNORE;  // TSTP TTIN TTOU: under job control
    } else if (trapset(sh, TRAP_EXIT) && sigkills(sig)) {
        mode = SIGM_CATCH;  // run the EXIT trap, then die
    }
    if (mode==SIGM_CATCH && (sh->entryign & sigbit(sig))) mode = SIGM_CLAIM;
    os_sigmode(sh->os, sig, mode);
    Sched *s = sh->sched;
    s->caught = mode==SIGM_DEFAULT || mode==SIGM_IGNORE ? s->caught & ~sigbit(sig)
                                                        : s->caught | sigbit(sig);
    s->fatal  = hup ? s->fatal | sigbit(sig) : s->fatal & ~sigbit(sig);
}

// An interactive shell's exec waits in its program's place (execpid).
// bash's exec'd program is $$, so signals sent to the shell reach the
// program (ossignals): the shell catches those that would end it,
// unless ignored, while the program runs. Off: as the traps say again.
static void execsigs(Shell *sh, b32 on)
{
    for (i32 sig = 1; sig < NSIGNAL; sig++) {
        if (!sigkills(sig)) continue;
        if (!on) {
            updatesigmode(sh, sig);
        } else if (!trapignored(sh, sig) && !((sh->hardign|sh->entryign) & sigbit(sig))) {
            os_sigmode(sh->os, sig, SIGM_CATCH);
            sh->sched->caught |= sigbit(sig);
        }
    }
}

// Set (cmd.data), ignore (empty cmd) or reset (null cmd) a trap.
static void settrap(Shell *sh, i32 idx, Str cmd)
{
    if (idx>0 && idx<NSIGNAL && (sh->hardign & sigbit(idx))) {
        return;  // ignored on entry: stays ignored
    }
    sh->shown = 0;  // a subshell lists its own table from now on
    if (!sh->traps) {
        if (!cmd.data) return;
        sh->traps = (Str *)salloc(sh->store, NTRAP*(iz)sizeof(Str));
    }
    sfreestr(sh->store, sh->traps[idx]);
    sh->traps[idx] = {};
    if (cmd.data) {
        sh->traps[idx] = sclone(sh->store, cmd);  // non-null even if empty
        sh->trapacts  |= cmd.len > 0;
    }
    if (idx == TRAP_EXIT) {
        for (i32 sig = 1; sig < NSIGNAL; sig++) updatesigmode(sh, sig);
    } else {
        updatesigmode(sh, idx);
    }
}

// Signals ignored on entry are listed as ignored traps, as bash does.
static void entrytraps(Shell *sh)
{
    if (!sh->hardign) return;
    sh->traps = (Str *)salloc(sh->store, NTRAP*(iz)sizeof(Str));
    for (i32 sig = 1; sig < NSIGNAL; sig++) {
        if (sh->hardign & sigbit(sig)) sh->traps[sig] = sclone(sh->store, "");
    }
}

// A subshell's table: the caught signals reset to their defaults and
// the ignored ones kept. ERR stays with errtrace, DEBUG and RETURN with
// functrace. Until it changes a trap, trap lists the parent's table.
static void subshelltraps(Shell *sh)
{
    Str *old = sh->traps;
    if (!old) return;
    Str *t = (Str *)salloc(sh->store, NTRAP*(iz)sizeof(Str));
    for (i32 i = 1; i < NSIGNAL; i++) {
        if (old[i].data && !old[i].len) t[i] = old[i];
    }
    if (sh->opt[O_ERRTRACE]) t[TRAP_ERR] = old[TRAP_ERR];
    if (sh->opt[O_FUNCTRACE]) {
        t[TRAP_DEBUG]  = old[TRAP_DEBUG];
        t[TRAP_RETURN] = old[TRAP_RETURN];
    }
    // bash's child for a stage's or job's simple command keeps EXIT
    // while it expands the words: an error there ends it through
    // exit_shell, which runs the action (see forkexpanded)
    if (sh->forked) t[TRAP_EXIT] = old[TRAP_EXIT];
    if (!sh->shown) sh->shown = old;
    sh->traps = t;
}

// That child's words have expanded: from here it has no EXIT action.
static void forkexpanded(Shell *sh)
{
    if (sh->traps) sh->traps[TRAP_EXIT] = {};
}

// The same for a fiber vproc, copying everything into its own store.
static void copytraps(Shell *c, Shell *sh)
{
    Store *st = c->store;
    c->traps = c->shown = 0;
    Str *list = sh->shown ? sh->shown : sh->traps;
    if (list) {
        c->shown = (Str *)salloc(st, NTRAP*(iz)sizeof(Str));
        for (i32 i = 0; i < NTRAP; i++) {
            c->shown[i] = sclone(st, list[i]);  // an empty one stays non-null
        }
    }
    if (sh->traps) {
        Str *saved = sh->traps;
        Str *t = (Str *)salloc(st, NTRAP*(iz)sizeof(Str));
        for (i32 i = 0; i < NTRAP; i++) {
            t[i] = sclone(st, saved[i]);
        }
        c->traps = t;
        Str *shown = c->shown;
        c->shown = 0;
        subshelltraps(c);
        c->shown = shown;
    }
}


// Running trap actions

// A readonly BASH_TRAPSIG, which bash failed to set for an action: its
// report_error, under set -e, ends the shell with $? or else 1 (with
// no EXIT action, if this is its).
static void trapsigexit(Shell *sh, i32 status)
{
    sh->status   = status ? status : 1;
    sh->exiting  = 1;
    sh->exitline = sh->line + 1;  // its EXIT action runs at this line
    escape(sh, ESC_EXIT);
}

// After a trap action: BASH_TRAPSIG goes back to what it was. bound:
// it was bound for the action; if not, it is readonly, and bash, which
// tries to restore it as it tried to set it, fails again. Returns true
// when that failure ends the shell, under set -e.
static b32 trapsigdone(Shell *sh, Arena scratch, b32 bound)
{
    if (bound) {
        poptemp(sh, "BASH_TRAPSIG");
        return 0;
    }
    shellerror(sh, scratch, "BASH_TRAPSIG: readonly variable");
    return sh->opt[O_ERREXIT];
}

// Run a trap's action as eval would, keeping $? (unless it returns
// from a function), the current line and the command being run.
// Returns the action's own status.
static i32 runtrap(Shell *sh, i32 idx)
{
    if (sh->intrap >= 10) {
        // Actions nested this deep (a trap sending its own signal):
        // bash recurses until it crashes
        sh->status  = 139;
        sh->exiting = 1;
        escape(sh, ESC_EXIT);
    }
    // Its bookkeeping (the depth, intrap, trapbusy, trapstatus and the
    // rest) goes back however the action ends, an escape included
    Escape e;
    escenter(sh, &e);
    i32   depth = ++sh->capdepth;
    Arena a     = *scratchat(sh, depth);
    Str   cmd   = clone(&a, sh->traps[idx]);  // it may change itself
    i32   status   = sh->status;
    i32   line     = sh->line;
    b32   lexeof   = sh->lexeof;  // bash saves its parser state
    i64   exitwarned = sh->exitwarned;  // exitwarning's builtins
    // BASH_COMMAND once its node was freed: the store copy may be
    // replaced while the action runs (keepcmdtext)
    CmdSave cmdsave = savecmd(sh, &a);
    i32   npstat   = sh->npstat;  // PIPESTATUS survives it, as $? does
    u8   *pstat    = alloc<u8>(&a, npstat);
    copybytes(pstat, pstatv(sh), npstat);
    sh->trapstatus = status;
    sh->trapfuncs  = sh->funcdepth;
    sh->intrap++;
    // Its text is parsed anew, so a condition's set -e and ERR do not
    // carry into it (escrestore puts them back), but eval, source or
    // command run as a condition turn both off for all they run
    if (!sh->errexitoff) sh->noerrexit = 0;
    if (idx >= TRAP_DEBUG) sh->trapbusy |= 1 << (idx-TRAP_DEBUG);
    // BASH_TRAPSIG: the trap's number, while it runs (not over a
    // readonly one, which stays as it is)
    Str num = fmti64(&a, idx);
    b32 trapsig = pushtemp(sh, a, "BASH_TRAPSIG", num, 1);
    sh->evaldepth++;
    b32 escaped = jmpset(e.jmp);
    if (!escaped) {
        if (!trapsig && sh->opt[O_ERREXIT]) trapsigexit(sh, status);
        // As bash, a signal's action is numbered from line 1, but DEBUG,
        // ERR and RETURN go on from the current line; its syntax errors
        // name the kind of trap
        Str name = idx==TRAP_DEBUG  ? Str("debug trap")  :
                   idx==TRAP_ERR    ? Str("error trap")  :
                   idx==TRAP_RETURN ? Str("return trap") : Str("trap");
        runsource(sh, cmd, name, a, 0, idx>=TRAP_DEBUG ? sh->line : 1);
    }
    i32 own = sh->status;
    escleave(sh, &e);
    escrestore(sh, &e);
    sh->line    = line;
    sh->lexeof  = lexeof;
    sh->exitwarned = exitwarned;
    // An abandoned action's stays, as in bash
    b32 ends = !escaped && trapsigdone(sh, a, trapsig);
    restorecmd(sh, cmdsave);
    if (escaped) {
        // Ending the shell from DEBUG, ERR or RETURN leaves it running
        // for the EXIT trap, as bash's in-progress flag
        b32 ends = e.why==ESC_EXIT || (e.why==ESC_FATAL && !sh->interactive);
        if (ends && idx>=TRAP_DEBUG) sh->trapbusy |= 1 << (idx-TRAP_DEBUG);
        escape(sh, e.why);
    } else if (ends) {
        trapsigexit(sh, own);
    }
    if (sh->flow != FLOW_RETURN) {
        sh->status = status;
    }
    if (!sh->pstatdirty) {
        copybytes(newpstat(sh, npstat), pstat, npstat);
    }
    return own;
}

// The outermost level, the shell itself rather than a subshell or a
// background job: there QUIT does nothing, as bash ignores it in every
// shell (its programs and subshells take the default).
static b32 shelltop(Shell *sh)
{
    return !sh->subshell && sh->sig==sh->sched->top;
}

// The outermost level of an interactive shell: there INT abandons the
// command for the next prompt, and TERM does nothing, as bash.
static b32 interactivetop(Shell *sh)
{
    return sh->interactive && shelltop(sh);
}

// Does the default action of sig do nothing at this level?
static b32 signoop(Shell *sh, i32 sig)
{
    return sigharmless(sig) || (sig==3 && shelltop(sh)) ||
           (sig==15 && interactivetop(sh));
}

// Whether the level acts on an INT sent to it alone (kill) itself
// while it waits for a child: trapped or ignored. Bash otherwise acts
// only if the child died of it too (see ossignals).
static b32 keepsint(Shell *sh)
{
    return trapignored(sh, 2) || trapset(sh, 2) || signoop(sh, 2);
}

// Whether the level dies of a HUP at once, untrapped: an interactive
// shell's outermost level, which bash's handler takes inside a wait.
static b32 hupdies(Shell *sh)
{
    return interactivetop(sh) && !trapignored(sh, 1) && !trapset(sh, 1);
}

static void histexit(Shell *);    // history.cpp
static void hangupjobs(Shell *);  // jobs.cpp

// Whether bash, dying of a HUP, would hang up its jobs: not while it
// runs what it runs as not interactive (a sourced file, a trap action,
// PROMPT_COMMAND).
static b32 hangupnow(Shell *sh)
{
    return !sh->sourcedepth && !sh->intrap && !(sh->iname=="PROMPT_COMMAND");
}

// An interactive shell's outermost level dying of HUP, as bash's
// termsig_handler: the history saved, unless it is off for the moment
// (eval, or not interactive), then HUP to its jobs. Its foreground job
// had its HUP as the signal came (hangupinner).
static void hangupshell(Shell *sh)
{
    sh->sched->hangup = 0;
    if (!hangupnow(sh)) return;
    if (!sh->evaldepth) histexit(sh);
    hangupjobs(sh);
}

// Die by a signal: the EXIT trap runs first, except for KILL and the
// signals bash leaves at their defaults (STKFLT PROF IO PWR, real
// time), then the level exits with 128+sig, reported as a death by
// that signal. An interactive shell hung up sees to its history and
// jobs before that (hangupshell).
[[noreturn]] static void sigdie(Shell *sh, i32 sig, Arena scratch)
{
    switch (sig) {
    case 9: case 16: case 27: case 29: case 30: break;
    default:
        if (sig==1 && interactivetop(sh)) hangupshell(sh);
        if (sig < 32) {
            sh->exitline = sh->line + 1;  // where it is: nothing unwound
            runexittrap(sh, scratch);
        }
    }
    sh->killsig = sig;
    sh->status  = 128 + sig;
    sh->exiting = 1;
    escape(sh, ESC_EXIT);
}

// An interactive shell's outermost level: a new line after the ^C the
// terminal echoed (a cooked Windows console echoes nothing), when INT
// abandons the command, or when a foreground job died of it while INT
// is trapped, as bash.
static void intrnewline(Shell *sh)
{
    if (!interactivetop(sh)) return;
    File  *in  = sh->fds->fd[0];
    Handle err = sh->sched->err;
    Handle h   = in && in->kind==F_OS ? in->h : err;
    if (!os_tty(sh->os, h, err, TTY_QUERY).noctl) fdwrite(sh, 2, "\n");
}

// The default action of a signal that does something: an interactive
// shell's outermost level abandons the command on INT (status 130),
// anything else dies.
[[noreturn]] static void sigdefault(Shell *sh, i32 sig, Arena scratch)
{
    if (sig==2 && interactivetop(sh)) {
        intrnewline(sh);  // back to the prompt, on a line of its own
        sh->status = 128 + 2;
        escape(sh, ESC_INTR);
    }
    sigdie(sh, sig, scratch);
}

// Act on this level's pending signals, lowest first.
// A child that bash would have forked was reaped. With a CHLD trap set
// its action runs once for it at the next safe point, as bash's
// SIGCHLD handling queues one per child: right after a foreground wait,
// inside the command's redirections, or later for a background job.
static void chldreaped(Shell *sh, i32 n)
{
    if (n>0 && !sh->inchld && trapset(sh, 17)) sh->chldtraps += n;
}

static void runchld(Shell *sh)
{
    while (sh->chldtraps > 0) {
        sh->chldtraps--;
        if (!trapset(sh, 17)) continue;
        sh->inchld = 1;
        runtrap(sh, 17);
        sh->inchld = 0;
    }
}

static void runsigs(Shell *sh, Arena scratch)
{
    if (sh->chldtraps) runchld(sh);
    Sigproc *p = sh->sig;
    while (p->pending) {
        i32 sig = __builtin_ctzll(p->pending) + 1;
        p->pending &= ~sigbit(sig);
        if (trapignored(sh, sig)) continue;
        if (p->bydefault & sigbit(sig)) {
            p->bydefault &= ~sigbit(sig);
            sigdefault(sh, sig, scratch);
        }
        if (sh->traps && sh->traps[sig].data) {
            runtrap(sh, sig);
            continue;
        }
        if (!signoop(sh, sig)) sigdefault(sh, sig, scratch);
    }
}

static void sigsend(Shell *, Sigproc *, i32);
static Sigproc *findsigproc(Sched *, i64 pid);

// A fresh pid for a level that is not a process of its own (BASHPID of
// a subshell, a fiber vproc): unique among every process, and naming
// its own (vpidowner), so that kill reaches it from any of them. A
// Windows pid is a multiple of 4, so an odd one is never real; a POSIX
// one is below 2^22 (Linux's pid_max).
static i64 newvpid(Shell *sh)
{
    Sched *s = sh->sched;
    i64    n = ++s->nvpid;
    if (sh->win32) return s->pid<<16 | (n<<1 & 0xffff) | 1;
    return ((i64)1<<22)*(n%((i64)1<<40) + 1) + s->pid;
}

// The real pid of the process a virtual pid belongs to, or 0 if pid is
// not virtual.
static i64 vpidowner(Shell *sh, i64 pid)
{
    if (sh->win32) return pid>>16>0 && (pid&1) ? pid>>16 : 0;
    return pid >= (i64)1<<22 ? pid & (((i64)1<<22) - 1) : 0;
}

// An untrapped HUP came for an interactive shell's outermost level
// (top), which bash takes inside its wait, never waiting for a child.
// Each level's foreground program or job (fgchild), and each program in
// place of a level (execpid), gets the HUP bash sends as it dies, to
// its jobs and so to what runs in its group, unless it would not hang
// up its jobs (hangupnow). Every other level dies of it, trap or not:
// those running in the outermost one's place (a comsub, a pipeline's
// last stage) end, for it to die once they have, and so do vprocs it
// may wait for, as bash's children would die of it or with bash. A
// pipeline's programs not in a group of their own get it before they
// are waited for (hangupstage).
static void hangupinner(Sched *s, Sigproc *top, b32 jobs)
{
    s->hangup = 1;
    for (Sigproc *q = s->sigprocs; q; q = q->next) {
        i64 kid = q->fgchild ? q->fgchild : q->execpid;
        if (kid && jobs) os_kill(s->os, kid, 1);
        q->fgchild = 0;
        if (q==top || q->execpid) continue;
        q->pending   |= sigbit(1);
        q->bydefault |= sigbit(1);
        if (q->task) taskinterrupt(s, q->task, 1);
    }
}

// A pipeline's program, not in a group of its own, about to be waited
// for while the outermost level dies of a HUP (hangupinner): it gets
// the HUP, as bash's job would in bash's group.
static void hangupstage(Shell *sh, Handle proc, i64 pid)
{
    if (sh->sched->hangup && proc!=BADHANDLE && pid>0) os_kill(sh->os, pid, 1);
}

// Take the signals that arrived from outside the process. Those sent
// to the process belong to its outermost level. Those sent to its
// group go to every level, as to every process of bash's foreground
// job. A level waiting for a foreground child only notes the
// terminal's INT, QUIT and TSTP (see waitdone); any other reaches it
// as it would reach bash, which has no handler for it while it waits:
// untrapped it ends the level at once, trapped it runs once the child
// ends. A level whose program bash would have exec'd leaves those to
// the program, which the group signal reached already. An INT sent
// to the process while its outermost level waits for a foreground
// child, other than a comsub, is noted likewise, as bash waits for the
// child and acts on it only if the child died of INT too. A HUP that
// an interactive shell's outermost level dies of ends it at once even
// while levels run in its place (hangupinner). True if any arrived.
static b32 ossignals(Sched *s)
{
    u64 own = os_sigpending(s->os);
    u64 grp = os_siggroup(s->os);
    b32 any = own || grp;
    if constexpr (LIBMODE) {
        // The terminal's ^C and ^\ reached the host, whose group took the
        // terminal back from a pipeline's group still running (its last
        // stage ended, or it fell back to shell code): relayed to that
        // group, with a CONT, as the kernel would have sent them there
        Sigproc *p   = s->top;
        u64      tty = lib_ttybits(s->os);
        if (tty && p && p->fgwait && p->fgchild<0) {
            for (u64 m = tty; m; m &= m-1) {
                os_kill(s->os, p->fgchild, __builtin_ctzll(m)+1);
            }
            os_kill(s->os, p->fgchild, 18);
        }
    }
    if ((own & sigbit(2)) && s->top && !s->top->execpid) {
        Sigproc *p  = s->top;
        Shell   *sh = p->sh;
        // the Shell holds a nested level's traps while it runs in place
        b32 keep = sh->sig!=p ? p->keepint : keepsint(sh);
        if (((sh->sig!=p && !p->comsub) || p->fgwait) && !keep) {
            p->waitsig |= sigbit(2);
            own &= ~sigbit(2);
        }
    }
    if (own && s->top && s->top->execpid) {
        // the process is its program, as bash would have exec'd it; a
        // terminal's program had the kernel's WINCH already
        u64 pass = own;
        if constexpr (LIBMODE) {
            if (lib_term(s->os)) pass &= ~sigbit(28);
        }
        for (u64 m = pass; m; m &= m-1) {
            os_kill(s->os, s->top->execpid, __builtin_ctzll(m)+1);
        }
    } else if (own && s->top) {
        // interrupting a wait builtin, or ending a read; one that kills
        // the level ends whatever it waits for (its program runs on)
        // As sigsend, an untrapped one that does nothing is dropped and
        // interrupts no wait or read builtin, only the editor's read,
        // which any signal ends (a resize)
        Sigproc *p  = s->top;
        Shell   *sh = p->sh;
        b32 dies = 0;
        b32 any  = p->task && p->task->anysig;
        for (u64 m = own; m && sh->sig==p; m &= m-1) {
            i32 sig = __builtin_ctzll(m) + 1;
            if (trapset(sh, sig)) continue;
            if (trapignored(sh, sig) || signoop(sh, sig)) {
                own &= ~sigbit(sig);
            } else {
                dies = 1;
            }
        }
        if ((own & sigbit(1)) && (sh->sig!=p ? p->hupdie : hupdies(sh))) {
            hangupinner(s, p, hangupnow(sh));
            dies = 1;
        }
        p->pending |= own;
        if (p->task && (own || any)) taskinterrupt(s, p->task, dies);
    }
    b32 levels = 0;
    for (LevelSig m; (m = os_levelsig(s->os)).sig;) {
        // sent from another process to one of this one's levels
        Sigproc *p = findsigproc(s, m.level);
        if (p) sigsend(p->sh, p, m.sig);
        levels = 1;
    }
    u64 term  = grp & (sigbit(2) | sigbit(3) | sigbit(20));
    u64 other = grp & ~term;
    for (Sigproc *p = s->sigprocs; grp && p; p = p->next) {
        if (p->sh->sig!=p || p->fgwait) {
            p->waitsig |= term;  // an outer level, or waiting for a program
        } else {
            for (u64 m = term; m; m &= m-1) {
                sigsend(p->sh, p, __builtin_ctzll(m)+1);
            }
        }
        for (u64 m = p->execpid ? 0 : other; m; m &= m-1) {
            sigsend(p->sh, p, __builtin_ctzll(m)+1);
        }
    }
    return any || levels;
}

static void takeossigs(Shell *sh)
{
    ossignals(sh->sched);
}

// A level's foreground child finished. Bash's cooperative rule for the
// terminal's signals that came meanwhile: the level acts on those the
// child died of (died, a mask), and drops the others, assuming the
// child handled them. On Windows a program's nonzero status (failed)
// counts as death by INT: a native program may end any way it likes
// on Ctrl-C (0xC000013A, 130, a Cygwin status, an error).
static void waitdone(Shell *sh, u64 died, b32 failed)
{
    Sigproc *p = sh->sig;
    takeossigs(sh);  // those that came during the wait were noted
    if (failed && sh->win32) died |= sigbit(2);
    p->pending |= p->waitsig & died;
    p->waitsig  = 0;
    p->fgwait   = 0;
}

// A safe point for signals.
static void polljobs(Shell *);
static void reappsubs(Shell *);

static void checksigs(Shell *sh, Arena scratch)
{
    takeossigs(sh);
    // Background jobs and procsubs that ended owe their CHLD traps now
    if (!sh->inchld && (sh->jobs || sh->psubs) && trapset(sh, 17)) {
        polljobs(sh);
        reappsubs(sh);
    }
    if (sh->sig->pending || sh->chldtraps) runsigs(sh, scratch);
}

// A pending signal whose default action ends this level does so now.
static void sigfatal(Shell *sh)
{
    for (u64 m = sh->sig->pending; m; m &= m-1) {
        i32 sig = __builtin_ctzll(m) + 1;
        if (!trapignored(sh, sig) && !trapset(sh, sig) && !signoop(sh, sig)) {
            sh->sig->pending &= ~sigbit(sig);
            Arena a = *scratchat(sh, sh->capdepth+1);
            sigdefault(sh, sig, a);
        }
    }
}

// A wait builtin a signal interrupted: one that kills this level does
// so at once, as bash's handler acts inside the wait, before $? is set;
// else its status is 128 plus the (trapped) signal's number.
static i32 waitintr(Shell *sh)
{
    sh->sched->cur->intr = 0;
    sigfatal(sh);
    u64 pend = sh->sig->pending;
    return pend ? 128 + __builtin_ctzll(pend) + 1 : 128;
}

// After a wait that failed, perhaps because a signal interrupted it:
// a signal that kills this level does so now. True if a signal was
// the cause.
static b32 sigtaken(Shell *sh)
{
    Task *t = sh->sched->cur;
    b32 intr = t->intr;
    t->intr = 0;
    intr |= ossignals(sh->sched);
    if (!intr) return 0;
    sigfatal(sh);
    return 1;
}

// Send a signal to a virtual process of this shell process.
static void sigsend(Shell *sh, Sigproc *p, i32 sig)
{
    if (!sig) return;
    if (p->execpid) {
        os_kill(sh->os, p->execpid, sig);  // as to the program bash exec'd
        return;
    }
    p->pending |= sigbit(sig);
    Shell *target = p->sh;
    if (target->sig != p) return;  // an outer level, busy with its child
    if (trapignored(target, sig) || (!target->traps || !target->traps[sig].data)) {
        if (trapignored(target, sig) || signoop(target, sig)) {
            p->pending &= ~sigbit(sig);
            return;
        }
        // It will die: fail whatever it waits for, except a task (a
        // blocked one is still the current task while the scheduler
        // takes the signal, a running one is never interrupted)
        if (p->task) taskinterrupt(sh->sched, p->task, 1);
        return;
    }
    if (p->task) taskinterrupt(sh->sched, p->task, 0);  // a read or wait builtin
}

static Sigproc *findsigproc(Sched *s, i64 pid)
{
    for (Sigproc *p = s->sigprocs; p; p = p->next) {
        if (p->pid == pid) return p;
    }
    return 0;
}

static void sigenter(Shell *sh, Sigproc *p, i64 pid, Task *task)
{
    Sched *s = sh->sched;
    p->pid     = pid;
    p->pending = 0;
    p->task    = task;
    p->sh      = sh;
    p->waitsig = 0;
    p->fgwait  = 0;
    p->execpid = 0;
    p->bydefault = 0;
    p->hupdie  = 0;
    p->fgchild = 0;
    p->next    = s->sigprocs;
    s->sigprocs = p;
    sh->sig    = p;
}

static void sigleave(Shell *sh, Sigproc *p)
{
    Sched *s = sh->sched;
    for (Sigproc **q = &s->sigprocs; *q; q = &(*q)->next) {
        if (*q == p) {
            *q = p->next;
            break;
        }
    }
}

// Run the EXIT trap, once, as the shell or a subshell that set one
// exits. Its own exit chooses the status; otherwise the status is the
// one it started with.
static void runexittrap(Shell *sh, Arena)
{
    if (!trapset(sh, TRAP_EXIT) || sh->exitran) return;
    // A fresh arena: the caller's may hold the commands just run, to
    // which BASH_COMMAND may still point (so keep its text first)
    keepcmdtext(sh, 0, (byte *)-1);
    Escape e;
    escenter(sh, &e);
    // Its depth is taken, so that traps it runs (ERR) use the next
    i32   depth   = ++sh->capdepth;
    Arena scratch = *scratchat(sh, depth);
    Str cmd = clone(&scratch, sh->traps[TRAP_EXIT]);
    sh->exitran = 1;
    i32 status = sh->status;
    sh->exiting = 0;
    sh->flow    = FLOW_NONE;
    sh->trapstatus = status;
    sh->trapfuncs  = sh->funcdepth;
    sh->intrap++;
    // As runtrap's (exit's unwinding may have put errexitoff back, see
    // runsource)
    if (!sh->errexitoff) sh->noerrexit = 0;
    // Each parse_and_execute bash left on its way here (-c, eval,
    // source, a command substitution) put back the line it began at,
    // unless its exit_shell ran this at once (report_error, a signal)
    if (sh->exitline) {
        sh->line = sh->exitline - 1;
    } else if (sh->penest) {
        sh->line = sh->peline;
    }
    i32 line    = sh->line;
    b32 trapsig = pushtemp(sh, scratch, "BASH_TRAPSIG", "0", 1);
    b32 errexit = sh->opt[O_ERREXIT];
    b32 escaped  = jmpset(e.jmp);
    b32 returned = 0;
    if (!escaped) {
        if (!trapsig && errexit) trapsigexit(sh, status);
        sh->staleredir = line + 1;  // as bash's reset_parser before it
        runsource(sh, cmd, "exit trap", scratch, 0, 1);  // as bash: line 1
        // a return in a function's trap ends it with its status, as
        // bash's return_catch there
        returned = sh->flow==FLOW_RETURN && sh->funcdepth;
    }
    // However the action ended: the depth, intrap and the rest go back
    escresume(sh, &e);
    sh->line = line;
    i32 own  = sh->status;
    if ((!escaped || e.why!=ESC_EXIT) && !returned) {
        // as bash, anything but exit or set -e there (a fatal error's
        // FORCE_EOF, an abandoned -c text's DISCARD) exits with the
        // status the trap began with
        sh->status = status;
    }
    // Even after exit, as bash, unless it never ran
    if ((trapsig || !errexit) && trapsigdone(sh, scratch, trapsig)) {
        sh->status = own ? own : 1;  // as trapsigexit, already exiting
    }
    sh->exiting = 1;
}

// Is u among the redirections in force (null: below them all)?
static b32 undoheld(Shell *sh, Undo *u)
{
    for (Undo *p = sh->undo; p; p = p->next) {
        if (p == u) return 1;
    }
    return !u;
}

// As bash's reset_local_contexts: every function's locals go, though
// the calls stay. The values are left for the level's end to drop.
static void hidelocals(Shell *sh)
{
    i32 depth = sh->funcdepth;
    for (Frame *f = sh->frame; f && depth>0; f = f->up, depth--) {
        for (iz i = 0; i < f->nlocals; i++) {
            Var *v = f->locals[i];
            Value **slot = &v->top;
            while (*slot && (*slot)->depth>depth) {
                slot = &(*slot)->below;
            }
            Value *top = *slot;
            if (top && top->depth==depth && !(top->attrs & V_TEMP)) {
                if (top->attrs & V_EXPORT) sh->exportgen++;
                jset(sh->store, slot, top->below);
                varchanged(sh, v->name);
            }
        }
    }
}

// set -e is ending the level, which has an EXIT trap: run it where bash
// does. bash jumps to its innermost parse_and_execute (eval, source, a
// command substitution, -c) or reader loop, unwinding nothing in a
// function but every local variable (not even that from a subshell's
// own code): the action runs in the function, with its FUNCNAME,
// BASH_SOURCE, positional parameters and redirections. Out of one, the
// parse_and_execute levels undo the redirections made in them, which is
// left to the level's end (errexitundo). Before the jump bash unwinds
// the innermost builtin or function call whose command has redirections
// (Shell.redirs): the catch of the call, or of the parse or file of the
// builtin, carries on (errexitcall). What bash unwinds otherwise is not
// copied: a builtin's call that runs code another way (command f >x),
// and calls or redirections between two parse_and_execute levels, which
// the outer one pops. The level's end runs the action then, after
// unwinding everything.
static void errexittrap(Shell *sh)
{
    if (!trapset(sh, TRAP_EXIT) || sh->exitran || sh->execed || sh->killsig) return;
    Lexer *p1 = 0, *pk = 0;
    b32 reader = 0;
    for (Lexer *L = sh->lexer; L && L!=sh->levellexer; L = L->up) {
        if (L->reader) {
            reader = 1;
        } else {
            p1 = p1 ? p1 : L;
            pk = L;
        }
    }
    if (sh->redirs.call) {
        return;  // errexitcall
    } else if (!sh->funcdepth) {
        sh->errexited = pk ? ERREXIT_TO : ERREXIT_NONE;
        sh->errundo   = pk ? pk->undo : 0;
        return;
    }
    if (p1) {
        if (p1->undo != pk->undo) return;
        Frame *f = sh->frame;
        for (i32 d = sh->funcdepth; d>sh->levelfuncs && f; d--, f = f->up) {
            for (Lexer *L = f->lexer; L && L!=p1 && L!=sh->levellexer; L = L->up) {
                if (!L->reader) return;
            }
        }
    }
    i32 depth = sh->funcdepth;
    if (p1 || (reader && !sh->opt[O_POSIX])) {
        hidelocals(sh);
        sh->funcdepth = 0;  // nor may it make any, as bash
    }
    runexittrap(sh, {});
    sh->funcdepth = depth;
    sh->errexited = ERREXIT_NONE;
}

// Has set -e unwound the call errexittrap left to its catch, here? fn:
// callfunction's, else a builtin's parse or sourced file.
static b32 errexitdue(Shell *sh, b32 fn)
{
    Redirs *r = &sh->redirs;
    if (!sh->errexited || !r->call) {
        return 0;
    } else if (fn) {
        return r->call == sh->funcdepth+1;
    }
    return r->call==-1-sh->funcdepth && r->lexer==sh->lexer && r->src==sh->srcframes;
}

// There, as bash's frame for the call's redirections: undo them, then
// carry on as from set -e here.
static void errexitcall(Shell *sh)
{
    Undo *mark = sh->redirs.mark;
    sh->redirs = {};
    if (undoheld(sh, mark)) unwind(sh, mark);
    errexittrap(sh);
}

// At the level's end, before its EXIT trap: the redirections set -e
// would have undone, back to base for all.
static void errexitundo(Shell *sh, Undo *base)
{
    if (sh->errexited == ERREXIT_ALL) {
        unwind(sh, base);
    } else if (sh->errexited==ERREXIT_TO && undoheld(sh, sh->errundo)) {
        unwind(sh, sh->errundo);
    }
}

// As bash, a function call or sourced file that does not inherit DEBUG,
// ERR or RETURN starts with it unset: it puts the caller's action aside
// and, as it returns, puts it back if the trap is still unset. An action
// it sets (or ignores) itself stays, for its callers too.
static Str traphide(Shell *sh, i32 idx)
{
    Str r = sh->traps ? sh->traps[idx] : Str{};
    if (r.data) sh->traps[idx] = {};
    return r;
}

static void trapunhide(Shell *sh, i32 idx, Str saved)
{
    if (!saved.data) return;
    if (sh->traps[idx].data) {
        sfreestr(sh->store, saved);
    } else {
        sh->traps[idx] = saved;
    }
}

// Should DEBUG, ERR or RETURN run now? Each runs once at a time.
static b32 pseudotrap(Shell *sh, i32 idx)
{
    return trapset(sh, idx) && !(sh->trapbusy & 1<<(idx-TRAP_DEBUG));
}

// ERR: after a command fails where set -e would act. Subshells reset
// it without errtrace.
static void runerrtrap(Shell *sh)
{
    if (pseudotrap(sh, TRAP_ERR)) runtrap(sh, TRAP_ERR);
}

// DEBUG: before a simple command, (( )), [[ ]] or a for iteration.
// Under extdebug, a non-zero status from the action skips the command,
// and 2 in a function or sourced file also returns from it. Returns
// whether to skip.
static b32 rundebugtrap(Shell *sh, Arena)
{
    if (!pseudotrap(sh, TRAP_DEBUG)) return 0;
    i32 own = runtrap(sh, TRAP_DEBUG);
    if (!sh->shopt[S_EXTDEBUG] || !own || sh->flow) return 0;
    if (own==2 && (sh->funcdepth || sh->sourcedepth)) {
        sh->flow   = FLOW_RETURN;
        sh->status = 2;
    }
    return 1;
}

// RETURN: as a function or a sourced file returns.
static void runreturntrap(Shell *sh, Arena)
{
    if (!pseudotrap(sh, TRAP_RETURN)) return;
    i32 flow = sh->flow;
    sh->flow = FLOW_NONE;
    runtrap(sh, TRAP_RETURN);
    if (!sh->flow) sh->flow = flow;
}

// Does a report of a death by sig name the job's pid and line? Not for
// SIGTERM, nor for a signal this shell traps or ignores itself.
static b32 longreport(Shell *sh, i32 sig)
{
    return sig!=15 && !trapignored(sh, sig) && !(sh->traps && sh->traps[sig].data);
}

// Report a foreground job killed by a signal, as bash does for any but
// SIGINT and SIGPIPE: the signal's description and the command, after
// the line and the pid unless longreport says otherwise.
static void reportsig(Shell *sh, Arena scratch, i32 sig, i64 pid, Str text)
{
    if (sig==2 || sig==13 || sig<=0 || sig>=NSIGNAL || sh->noreport) return;
    Str desc = sig<32 ? sigdescs[sig]
             : sig<34 ? concat(&scratch, "Unknown signal ", fmti64(&scratch, sig))
             : concat(&scratch, "Real-time signal ", fmti64(&scratch, sig-34));
    flushbout(sh);
    Buf b(&scratch, 128 + text.len);
    if (longreport(sh, sig)) {
        msgprefix(sh, &b);
        Str p = fmti64(&scratch, pid);
        for (iz i = p.len; i < 5; i++) putbyte(&b, ' ');
        print(&b, p);
        putbyte(&b, ' ');
    }
    print(&b, desc);
    for (iz i = desc.len; i < 27; i++) putbyte(&b, ' ');
    print(&b, text);
    putbyte(&b, '\n');
    fdwrite(sh, 2, finish(&b));
}


// Builtins

// "trap -- 'cmd' SIGNAME", with the action quoted as bash does.
static void printtrap(Shell *sh, Arena scratch, Str cmd, i32 idx)
{
    Buf b(&scratch, cmd.len + 32);
    print(&b, "trap -- '");
    for (iz i = 0; i < cmd.len; i++) {
        if (cmd[i] == '\'') {
            print(&b, "'\\''");
        } else {
            putbyte(&b, cmd[i]);
        }
    }
    print(&b, "' ");
    Str name = trapname(&scratch, idx, 1);
    print(&b, name.len ? name : fmti64(&scratch, idx));
    putbyte(&b, '\n');
    bprint(sh, finish(&b));
}

// The table trap lists: a subshell's parent's, until it changes one.
static Str *listedtraps(Shell *sh)
{
    return sh->shown ? sh->shown : sh->traps;
}

// kill -l and trap -l: the numbered table, five to a row.
static void siglisting(Shell *sh, Arena scratch)
{
    i32 col = 0;
    for (i32 sig = 1; sig < NSIGNAL; sig++) {
        if (sig==32 || sig==33) continue;
        Buf b(&scratch, 32);
        Str n = fmti64(&scratch, sig);
        if (n.len < 2) putbyte(&b, ' ');
        print(&b, n);
        print(&b, ") ");
        print(&b, trapname(&scratch, sig, 1));
        print(&b, ++col%5 ? "\t" : "\n");
        bprint(sh, finish(&b));
    }
    if (col % 5) bprint(sh, "\n");
}

static i32 b_trap(Shell *sh, Str *args, iz nargs, Arena scratch)
{
    b32 list = 0, print_ = 0, action = 0;
    iz  i = 1;
    for (; i<nargs && args[i].len>1 && args[i][0]=='-'; i++) {
        Str a = args[i];
        if (a == "--") {
            i++;
            break;
        }
        for (iz k = 1; k < a.len; k++) {
            switch (a[k]) {
            case 'l': list   = 1; break;
            case 'p': print_ = 1; break;
            case 'P': action = 1; break;
            default:
                invalidoption(sh, scratch, "trap", span(a.data+k-1, a.data+k+1));
                return 2;
            }
        }
    }
    if (list) {
        siglisting(sh, scratch);
        return 0;
    }
    if (action && print_) {
        builtinerror(sh, scratch, "trap", "cannot specify both -p and -P");
        return 2;
    }
    if (action && i==nargs) {
        builtinerror(sh, scratch, "trap", "-P requires at least one signal name");
        return 2;
    }
    i32 status = 0;
    if (print_ || action || i==nargs) {
        Str *t = listedtraps(sh);
        if (i == nargs) {
            for (i32 idx = 0; idx < NTRAP; idx++) {
                if (t && t[idx].data) printtrap(sh, scratch, t[idx], idx);
            }
            return 0;
        }
        for (; i < nargs; i++) {
            i32 idx = parsesig(args[i], 1);
            if (idx < 0) {
                Str msg = concat(&scratch, args[i], ": invalid signal specification");
                builtinerror(sh, scratch, "trap", msg);
                status = 1;
            } else if (t && t[idx].data) {
                if (action) {
                    bprint(sh, t[idx]);
                    bprint(sh, "\n");
                } else {
                    printtrap(sh, scratch, t[idx], idx);
                }
            }
        }
        return status;
    }

    // An action and signals, or one signal to reset
    Str cmd    = args[i];
    b32 number = cmd.len > 0;
    for (iz k = 0; k < cmd.len; k++) number &= digit(cmd[k]);
    b32 reset  = 1;
    if (i+1 == nargs) {
        // One operand: a signal to reset
        if (parsesig(cmd, 1) < 0) {
            usageerror(sh, scratch, "trap");
            return 2;
        }
    } else if (cmd == "-") {
        i++;
    } else if (!number) {
        reset = 0;
        i++;
    }  // else POSIX: a leading unsigned number is a signal too
    for (; i < nargs; i++) {
        i32 idx = parsesig(args[i], 1);
        if (idx < 0) {
            Str msg = concat(&scratch, args[i], ": invalid signal specification");
            builtinerror(sh, scratch, "trap", msg);
            status = 1;
            continue;
        }
        Str c = {};
        if (!reset) {
            c = cmd;
            if (!c.data) c.data = (u8 *)args;  // empty: ignore
        }
        settrap(sh, idx, c);
    }
    return status;
}

// kill -l with arguments: names for numbers (an exit status above 128
// names its signal), numbers for names.
static i32 killlist(Shell *sh, Arena scratch, Str *args, iz nargs)
{
    i32 status = 0;
    for (iz i = 0; i < nargs; i++) {
        Str a = args[i];
        if (a.len && digit(a[0])) {
            i64 n = 0;
            b32 ok = 1;
            for (iz k = 0; ok && k<a.len; k++) {
                ok = digit(a[k]);
                if (ok && n<100000) n = n*10 + (a[k] - '0');
            }
            if (ok && n>128) n -= 128;
            if (!ok || n>=NSIGNAL) {
                Str msg = concat(&scratch, a, ": invalid signal specification");
                builtinerror(sh, scratch, "kill", msg);
                status = 1;
                continue;
            }
            Str name = trapname(&scratch, (i32)n, 0);
            if (name.len) {
                bprint(sh, name);
                bprint(sh, "\n");
            }
            continue;
        }
        i32 sig = parsesig(a, 0);
        if (sig < 0) {
            Str msg = concat(&scratch, a, ": invalid signal specification");
            builtinerror(sh, scratch, "kill", msg);
            status = 1;
            continue;
        }
        bprinti(sh, sig);
        bprint(sh, "\n");
    }
    return status;
}

// Send a signal to a pid: this process's own virtual processes first
// (its outermost level has its real pid), then a level of another of
// our shell processes, else the platform's.
static i32 killpid(Shell *sh, i64 pid, i32 sig)
{
    Sched *s = sh->sched;
    Sigproc *p = findsigproc(s, pid);
    if (p && pid==s->pid && (sig==19 || (sig>=20 && sig<=22)) &&
            (sig==19 || (!trapignored(p->sh, sig) && !trapset(p->sh, sig)))) {
        // A stop signal to the process itself that stops it: the
        // kernel's to act on. A trapped or ignored one is the shell's.
        if constexpr (LIBMODE) {
            // In a terminal run the process is the host's, which must
            // not stop: the interactive shell takes TSTP, TTIN and TTOU
            // as bash's ignores them, and STOP stays refused
            if (sig!=19 && interactivetop(sh) && sh->startpgid) {
                sigsend(sh, p, sig);
                return 0;
            }
        }
        return os_kill(sh->os, pid, sig);
    }
    if (p) {
        sigsend(sh, p, sig);
        return 0;
    }
    i64 owner = vpidowner(sh, pid);
    if (owner == s->pid) return E_SRCH;  // a level that has ended
    if (owner) {
        i32 err = os_siglevel(sh->os, owner, pid, sig);
        return err==E_NOSYS ? E_SRCH : err;
    }
    return os_kill(sh->os, pid, sig);
}

static i32 jobkill(Shell *, Arena, Str spec, i32 sig);  // jobs.cpp

static i32 b_kill(Shell *sh, Str *args, iz nargs, Arena scratch)
{
    i32 sig = 15;
    iz  i   = 1;
    if (i < nargs && (args[i]=="-l" || args[i]=="-L")) {
        i++;
        if (i<nargs && args[i]=="--") i++;
        if (i == nargs) {
            siglisting(sh, scratch);
            return 0;
        }
        return killlist(sh, scratch, args+i, nargs-i);
    }
    if (i < nargs && args[i].len>1 && args[i][0]=='-' && !(args[i]=="--")) {
        Str a = args[i];
        Str spec = {};
        if (a=="-s" || a=="-n") {
            if (i+1 == nargs) {
                Str msg = concat(&scratch, a, ": option requires an argument");
                builtinerror(sh, scratch, "kill", msg);
                return 1;
            }
            spec = args[++i];
        } else if (a.len>2 && a[1]=='s') {
            spec = cuthead(a, 2);
        } else {
            spec = cuthead(a, 1);
        }
        sig = parsesig(spec, 0);
        if (sig < 0) {
            Str msg = concat(&scratch, spec, ": invalid signal specification");
            builtinerror(sh, scratch, "kill", msg);
            return 1;
        }
        i++;
    }
    if (i<nargs && args[i]=="--") i++;
    if (i == nargs) {
        usageerror(sh, scratch, "kill");
        return 2;
    }
    i32 status = 0;
    for (; i < nargs; i++) {
        Str a = args[i];
        i64 pid;
        if (a.len && a[0]=='%') {
            i32 err = jobkill(sh, scratch, a, sig);
            if (err < 0) {
                status = 1;
            } else if (err) {
                Str msg = concat3(&scratch, a, Str(": "), errtext(err));
                builtinerror(sh, scratch, "kill", msg);
                status = 1;
            }
            continue;
        }
        Str digits = a.len && a[0]=='-' ? cuthead(a, 1) : a;
        b32 ok = digits.len>0;
        for (iz k = 0; k < digits.len; k++) ok &= digit(digits[k]);
        if (!ok || !parsei64(a, &pid)) {
            Str msg = concat3(&scratch, "`", a, "': not a pid or valid job spec");
            builtinerror(sh, scratch, "kill", msg);
            status = 1;
            continue;
        }
        i32 err = killpid(sh, pid, sig);
        if (err) {
            Buf b(&scratch, 64);
            print(&b, "(");
            print(&b, pid);
            print(&b, ") - ");
            print(&b, errtext(err));
            builtinerror(sh, scratch, "kill", finish(&b));
            status = 1;
        }
    }
    return status;
}

// Report a pipeline whose last stage died by a signal: one line for
// SIGTERM, as for a single command, else a line per stage with its
// pid and how it ended.
static void reportpipeline(Shell *sh, Arena scratch, Node **stages, i32 n, i32 *statuses,
                           i64 *pids, Node *job)
{
    i32 sig = (statuses[n-1] & 255) - 128;
    if (sig==2 || sig==13 || sh->noreport) return;
    if (!longreport(sh, sig)) {
        Node c = *job;
        c.flags &= ~(CMD_INVERT|CMD_TIME|CMD_TIMEPOSIX);
        Printer *p = shellprinter(sh, &scratch);
        printcmd(p, &c);
        reportsig(sh, scratch, sig, pids[n-1], finish(&p->b));
        return;
    }
    flushbout(sh);
    Buf b(&scratch, 256);
    for (i32 k = 0; k < n; k++) {
        i32 st = statuses[k];
        if (k) {
            print(&b, "     ");
        } else {
            msgprefix(sh, &b);
        }
        Str p = fmti64(&scratch, pids[k]);
        for (iz i = p.len; i < 5; i++) putbyte(&b, ' ');
        print(&b, p);
        putbyte(&b, ' ');
        Str desc = "Done";
        if (st & WSIGNALED) {
            i32 s = (st & 255) - 128;
            desc = s<32 ? sigdescs[s] : concat(&scratch, "Real-time signal ", fmti64(&scratch, s-34));
        } else if (st & 255) {
            desc = concat(&scratch, "Exit ", fmti64(&scratch, st & 255));
        }
        print(&b, desc);
        for (iz i = desc.len; i < 27; i++) putbyte(&b, ' ');
        if (k) print(&b, "| ");
        Printer *pr = shellprinter(sh, &scratch);
        printcmd(pr, stages[k]);
        print(&b, finish(&pr->b));
        putbyte(&b, '\n');
    }
    fdwrite(sh, 2, finish(&b));
}
