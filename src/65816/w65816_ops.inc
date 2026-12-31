// SPDX-License-Identifier: GPL-3.0-or-later
/* w65816_ops.inc - the 65816's instructions after the opcode fetch: decode, address, execute.
 * Included twice: by w65_exec() (w65816.h: bus cycles through the host's callouts) and by the native mode fast
 * interpreter (w65fast.h: memory directly, cycles counted). The includer declares opc op md cls wide snew wrap16
 * ea fl ins and defines RD WR IO POLL ARG PCA PUSH(v) PULL() and W65O_DONE (the instruction is finished). Only
 * public / W65I_ names from w65816.h: its short ones (P_M, ST, ...) are undefined at its end. */
    ins = w65i_tbl[opc];
    fl  = w65i_dflags[opc];
    op = ins.op; md = ins.md;
    cls = fl & 3; snew = (fl & W65I_DF_SNEW) != 0;
    switch ((fl >> 4) & 3) {
    case 0:  wide = false;           break;
    case 1:  wide = !w65i_m8(c);     break;
    case 2:  wide = !w65i_x8(c);     break;
    default: wide = true;            break;
    }
    ea = 0; wrap16 = false;

    switch (md) {

    /* ---------------------------------------------------------- immediate */
    case W65I_MD_IMM: {
        uint16_t d;
        if (!wide) POLL();
        d = ARG();
        if (wide) { POLL(); d |= (uint16_t)(ARG() << 8); }
        w65i_exec_read(c, op, d, wide, md);
        W65O_DONE; }

    /* ----------------------------------------------------------- absolute */
    case W65I_MD_ABS: {
        uint32_t l = ARG(), h = ARG();
        ea = (uint32_t)c->dbr << 16 | (h << 8) | l; wrap16 = false;
        goto data_phase; }

    case W65I_MD_ABX: case W65I_MD_ABY: {
        uint32_t l = ARG(), h = ARG();
        uint32_t base = ((uint32_t)c->dbr << 16) | (h << 8) | l;
        uint16_t idx = (md == W65I_MD_ABX) ? c->x : c->y;
        bool cross = ((base & 0xFF) + (idx & 0xFF)) > 0xFF;
        ea = (base + idx) & 0xFFFFFF; wrap16 = false;
        if (cls != W65I_CLS_R || !w65i_x8(c) || cross)
            IO((base & 0xFFFF00) | ((base + idx) & 0xFF));
        goto data_phase; }

    case W65I_MD_ALG: case W65I_MD_ALX: {
        uint32_t l = ARG(), m = ARG(), h = ARG();
        ea = l | (m << 8) | (h << 16);
        if (md == W65I_MD_ALX) ea = (ea + c->x) & 0xFFFFFF;
        wrap16 = false;
        goto data_phase; }

    /* -------------------------------------------------- direct page family */
    case W65I_MD_DP: {
        uint8_t off = ARG();
        if (c->d & 0xFF) IO(PCA());
        ea = w65i_dpa(c, off); wrap16 = true;
        goto data_phase; }

    case W65I_MD_DPX: case W65I_MD_DPY: {
        uint8_t off = ARG();
        if (c->d & 0xFF) IO(PCA());
        IO(PCA());
        ea = w65i_dpa(c, (uint32_t)off + (md == W65I_MD_DPX ? c->x : c->y)); wrap16 = true;
        goto data_phase; }

    case W65I_MD_IND: {
        uint8_t off = ARG(); uint32_t l, h;
        if (c->d & 0xFF) IO(PCA());
        l = RD(w65i_dpa(c, off));
        h = RD(w65i_dpa(c, (uint32_t)off + 1));
        ea = ((uint32_t)c->dbr << 16) | l | (h << 8); wrap16 = false;
        goto data_phase; }

    case W65I_MD_INY: {
        uint8_t off = ARG(); uint32_t l, h, base; bool cross;
        if (c->d & 0xFF) IO(PCA());
        l = RD(w65i_dpa(c, off));
        h = RD(w65i_dpa(c, (uint32_t)off + 1));
        base = ((uint32_t)c->dbr << 16) | l | (h << 8);
        cross = ((base & 0xFF) + (c->y & 0xFF)) > 0xFF;
        ea = (base + c->y) & 0xFFFFFF; wrap16 = false;
        if (cls != W65I_CLS_R || !w65i_x8(c) || cross)
            IO((base & 0xFFFF00) | ((base + c->y) & 0xFF));
        goto data_phase; }

    case W65I_MD_INX: {
        uint8_t off = ARG(); uint32_t l, h;
        if (c->d & 0xFF) IO(PCA());
        IO(PCA());
        l = RD(w65i_dpa(c, (uint32_t)off + c->x));
        h = RD(w65i_dpa(c, (uint32_t)off + c->x + 1));
        ea = ((uint32_t)c->dbr << 16) | l | (h << 8); wrap16 = false;
        goto data_phase; }

    case W65I_MD_INL: case W65I_MD_ILY: {
        uint8_t off = ARG(); uint32_t l, m, h, ptr;
        if (c->d & 0xFF) IO(PCA());
        l = RD(w65i_dpa(c, off));
        m = RD(w65i_dpa(c, (uint32_t)off + 1));
        h = RD(w65i_dpa(c, (uint32_t)off + 2));
        ptr = l | (m << 8) | (h << 16);
        ea = (md == W65I_MD_ILY) ? ((ptr + c->y) & 0xFFFFFF) : ptr; wrap16 = false;
        goto data_phase; }

    case W65I_MD_PEI: {
        uint8_t off = ARG(); uint32_t l, h;
        if (c->d & 0xFF) IO(PCA());
        l = RD(w65i_dpa(c, off));
        h = RD(w65i_dpa(c, (uint32_t)off + 1));
        PUSH((uint8_t)h);
        POLL();
        PUSH((uint8_t)l);
        W65O_DONE; }

    /* ------------------------------------------------------ stack relative */
    case W65I_MD_SR: {
        uint8_t off = ARG();
        IO(PCA());
        ea = (uint16_t)(c->s + off); wrap16 = true;
        goto data_phase; }

    case W65I_MD_SRY: {
        uint8_t off = ARG(); uint32_t l, h;
        IO(PCA());
        l = RD((uint16_t)(c->s + off));
        h = RD((uint16_t)(c->s + off + 1));
        IO(PCA());
        ea = ((((uint32_t)c->dbr << 16) | l | (h << 8)) + c->y) & 0xFFFFFF; wrap16 = false;
        goto data_phase; }

    /* ------------------------------------------------------ implied / misc */
    case W65I_MD_IMP:
        POLL(); IO(PCA());
        w65i_exec_imp(c, op);
        W65O_DONE;

    case W65I_MD_IMP3:                       /* XBA */
        IO(PCA()); POLL(); IO(PCA());
        w65i_exec_imp(c, op);
        W65O_DONE;

    case W65I_MD_WDM:
        POLL(); (void)ARG();
        W65O_DONE;

    case W65I_MD_REP: {
        uint8_t m = ARG();
        POLL(); IO(PCA());
        if (op == W65I_O_REP) c->p &= (uint8_t)~m; else c->p |= m;
        if (c->e) c->p |= W65_P_M | W65_P_X;
        w65i_fix_index_width(c);
        W65O_DONE; }

    case W65I_MD_WAI: {
        bool irq;
        IO(PCA()); IO(PCA());
        for (;;) {
            irq = w65i_sample(c);
            if (c->nmi_edge || irq) break;
            c->wai = true;
            IO(PCA());
        }
        c->wai = false;
        c->poll = c->nmi_edge || (irq && !(c->p & W65_P_I));
        W65O_DONE; }

    case W65I_MD_STP:
        IO(PCA()); IO(PCA());
        c->stopped = true;
        return false;

    /* ------------------------------------------------------------ branches */
    case W65I_MD_BRA: {
        uint8_t d;
        POLL();
        d = ARG();
        if (w65i_cond(c, op)) {
            uint16_t target = (uint16_t)(c->pc + (int8_t)d);
            POLL();
            IO(PCA());
            if (c->e && ((target ^ c->pc) & 0xFF00)) {
                POLL();
                IO(((uint32_t)c->pbr << 16) | (c->pc & 0xFF00) | (target & 0xFF));
            }
            c->pc = target;
        }
        W65O_DONE; }

    case W65I_MD_BRL: {
        uint16_t t = ARG();
        t |= (uint16_t)(ARG() << 8);
        POLL(); IO(PCA());
        c->pc = (uint16_t)(c->pc + (int16_t)t);
        W65O_DONE; }

    /* --------------------------------------------------------------- jumps */
    case W65I_MD_JMP: {
        uint16_t t = ARG();
        POLL();
        t |= (uint16_t)(ARG() << 8);
        c->pc = t;
        W65O_DONE; }

    case W65I_MD_JML: {
        uint16_t t = ARG(); uint8_t bank;
        t |= (uint16_t)(ARG() << 8);
        POLL();
        bank = ARG();
        c->pc = t; c->pbr = bank;
        W65O_DONE; }

    case W65I_MD_JMPI: {
        uint16_t t = ARG(); uint32_t l, h;
        t |= (uint16_t)(ARG() << 8);
        l = RD(t);
        POLL();
        h = RD((uint16_t)(t + 1));
        c->pc = (uint16_t)(l | (h << 8));
        W65O_DONE; }

    case W65I_MD_JMLI: {
        uint16_t t = ARG(); uint32_t l, m, h;
        t |= (uint16_t)(ARG() << 8);
        l = RD(t);
        m = RD((uint16_t)(t + 1));
        POLL();
        h = RD((uint16_t)(t + 2));
        c->pc = (uint16_t)(l | (m << 8)); c->pbr = (uint8_t)h;
        W65O_DONE; }

    case W65I_MD_JMPX: {
        uint16_t t = ARG(); uint32_t l, h;
        t |= (uint16_t)(ARG() << 8);
        IO(PCA());
        l = RD(((uint32_t)c->pbr << 16) | (uint16_t)(t + c->x));
        POLL();
        h = RD(((uint32_t)c->pbr << 16) | (uint16_t)(t + c->x + 1));
        c->pc = (uint16_t)(l | (h << 8));
        W65O_DONE; }

    case W65I_MD_JSR: {
        uint16_t t = ARG();
        t |= (uint16_t)(ARG() << 8);
        IO(PCA());
        PUSH((uint8_t)((uint16_t)(c->pc - 1) >> 8));
        POLL();
        PUSH((uint8_t)(c->pc - 1));
        c->pc = t;
        W65O_DONE; }

    case W65I_MD_JSL: {
        uint16_t t = ARG(); uint8_t bank;
        t |= (uint16_t)(ARG() << 8);
        PUSH(c->pbr);
        IO(PCA());
        bank = ARG();
        PUSH((uint8_t)((uint16_t)(c->pc - 1) >> 8));
        POLL();
        PUSH((uint8_t)(c->pc - 1));
        c->pc = t; c->pbr = bank;
        W65O_DONE; }

    case W65I_MD_JSRX: {
        uint16_t t = ARG(); uint32_t l, h;
        PUSH((uint8_t)(c->pc >> 8));
        PUSH((uint8_t)c->pc);
        t |= (uint16_t)(ARG() << 8);
        IO(PCA());
        l = RD(((uint32_t)c->pbr << 16) | (uint16_t)(t + c->x));
        POLL();
        h = RD(((uint32_t)c->pbr << 16) | (uint16_t)(t + c->x + 1));
        c->pc = (uint16_t)(l | (h << 8));
        W65O_DONE; }

    /* ------------------------------------------------------------- returns */
    case W65I_MD_RTS: {
        uint16_t t;
        IO(PCA()); IO(c->s);
        t = PULL();
        t |= (uint16_t)(PULL() << 8);
        POLL(); IO(c->s);
        c->pc = (uint16_t)(t + 1);
        W65O_DONE; }

    case W65I_MD_RTL: {
        uint16_t t; uint8_t bank;
        IO(PCA()); IO(c->s);
        t = PULL();
        t |= (uint16_t)(PULL() << 8);
        POLL();
        bank = PULL();
        c->pc = (uint16_t)(t + 1); c->pbr = bank;
        W65O_DONE; }

    case W65I_MD_RTI: {
        uint16_t t;
        IO(PCA()); IO(c->s);
        c->p = PULL();
        if (c->e) c->p |= W65_P_M | W65_P_X;
        w65i_fix_index_width(c);
        t = PULL();
        if (c->e) {
            POLL();
            t |= (uint16_t)(PULL() << 8);
            c->pc = t;
        } else {
            uint8_t bank;
            t |= (uint16_t)(PULL() << 8);
            POLL();
            bank = PULL();
            c->pc = t; c->pbr = bank;
        }
        W65O_DONE; }

    /* -------------------------------------------------------- push / pull */
    case W65I_MD_PUSH: {
        uint16_t v;
        IO(PCA());
        switch (op) {
        case W65I_K_PHA: v = c->a; break;
        case W65I_K_PHX: v = c->x; break;
        case W65I_K_PHY: v = c->y; break;
        case W65I_K_PHP: v = c->e ? (c->p | 0x30) : c->p; break;
        case W65I_K_PHB: v = c->dbr; break;
        case W65I_K_PHK: v = c->pbr; break;
        default:         v = c->d; break;   /* PHD */
        }
        if (wide) { PUSH((uint8_t)(v >> 8)); POLL(); }
        else POLL();
        PUSH((uint8_t)v);
        W65O_DONE; }

    case W65I_MD_PULL: {
        uint16_t v;
        IO(PCA()); IO(c->s);
        if (!wide) POLL();
        v = PULL();
        if (wide) { POLL(); v |= (uint16_t)(PULL() << 8); }
        w65i_apply_pull(c, op, v, wide);
        W65O_DONE; }

    case W65I_MD_PEA: {
        uint16_t t = ARG();
        t |= (uint16_t)(ARG() << 8);
        PUSH((uint8_t)(t >> 8));
        POLL();
        PUSH((uint8_t)t);
        W65O_DONE; }

    case W65I_MD_PER: {
        uint16_t t = ARG();
        t |= (uint16_t)(ARG() << 8);
        IO(PCA());
        t = (uint16_t)(c->pc + (int16_t)t);
        PUSH((uint8_t)(t >> 8));
        POLL();
        PUSH((uint8_t)t);
        W65O_DONE; }

    /* ---------------------------------------------------------- block move */
    case W65I_MD_MVN: case W65I_MD_MVP: {
        uint8_t dst = ARG(), src = ARG(); uint8_t v; int dir = (md == W65I_MD_MVN) ? 1 : -1;
        v = RD(((uint32_t)src << 16) | c->x);
        c->dbr = dst;
        WR(((uint32_t)c->dbr << 16) | c->y, v);
        IO(((uint32_t)c->dbr << 16) | c->y);
        POLL();
        IO(((uint32_t)c->dbr << 16) | c->y);
        w65i_set_x(c, (uint16_t)(c->x + dir), !w65i_x8(c));
        w65i_set_y(c, (uint16_t)(c->y + dir), !w65i_x8(c));
        c->a--;
        if (c->a != 0xFFFF) c->pc -= 3;      /* re-execute the instruction */
        W65O_DONE; }

    case W65I_MD_BRK:                        /* BRK / COP: op holds the interrupt kind */
        w65i_interrupt(c, op);
        W65O_DONE;

    default:
        W65O_DONE;                         /* not reached for the tables above */
    }

    /* -------------------------------------------- shared data phase */
data_phase:
    if (cls == W65I_CLS_W) {
        uint16_t v = w65i_store_val(c, op);
        if (!wide) POLL();
        WR(ea, (uint8_t)v);
        if (wide) { POLL(); WR(w65i_hi_addr(ea, wrap16), (uint8_t)(v >> 8)); }
    } else if (cls == W65I_CLS_R) {
        uint16_t d;
        if (!wide) POLL();
        d = RD(ea);
        if (wide) { POLL(); d |= (uint16_t)(RD(w65i_hi_addr(ea, wrap16)) << 8); }
        w65i_exec_read(c, op, d, wide, md);
    } else {                                 /* read-modify-write */
        uint16_t d = RD(ea);
        if (wide) {
            uint32_t hi = w65i_hi_addr(ea, wrap16);
            d |= (uint16_t)(RD(hi) << 8);
            IO(hi);
            d = w65i_rmw(c, op, d, true);
            WR(hi, (uint8_t)(d >> 8));
        } else {
            /* Emulation mode writes the unmodified value back (as the NMOS 6502: the W65C816S data sheet; VICE
             * 65816core.c LOAD_*_RRW). Native mode has an internal cycle instead. */
            if (c->e) WR(ea, (uint8_t)d);
            else IO(ea);
            d = w65i_rmw(c, op, d, false);
        }
        POLL();
        WR(ea, (uint8_t)d);
    }
    W65O_DONE;
