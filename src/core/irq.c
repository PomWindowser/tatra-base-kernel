/*
 * irq.c - 8259 PIC, 1000 Hz PIT and the PS/2 keyboard.
 *
 * The PIC is kept in legacy mode even when the Local APIC is enabled because
 * the PIT and the keyboard controller still deliver through it on every machine
 * this kernel targets. The PIT stays the monotonic clock: it is cheap to read
 * and does not depend on the APIC calibration succeeding.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1
#define PIT_CH0   0x40
#define PIT_CMD   0x43
#define KBD_DATA  0x60
#define KBD_STATUS 0x64

static volatile u32 ticks;
static volatile u32 resched;
static int (*handlers[16])(void *ctx);
static void *handler_ctx[16];

/* US English PS/2 Set 1 scancode tables. The 0xE0 prefix is handled in
 * kbd_irq() because those keys reuse the same base make codes. */
static const char keymap[128] = {
    [0x01] = 0x1B, [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4',
    [0x06] = '5', [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9',
    [0x0B] = '0', [0x0C] = '-', [0x0D] = '=', [0x0E] = 0x08, [0x0F] = '\t',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = '\n', [0x1D] = 0, [0x1E] = 'a',
    [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g', [0x23] = 'h',
    [0x24] = 'j', [0x25] = 'k', [0x26] = 'l', [0x27] = ';', [0x28] = '\'',
    [0x29] = '`', [0x2A] = 0, [0x2B] = '\\', [0x2C] = 'z', [0x2D] = 'x',
    [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b', [0x31] = 'n', [0x32] = 'm',
    [0x33] = ',', [0x34] = '.', [0x35] = '/', [0x36] = 0, [0x37] = '*',
    [0x38] = 0, [0x39] = ' ', [0x3A] = 0, [0x3B] = 0, [0x3C] = 0, [0x3D] = 0,
    [0x3E] = 0, [0x3F] = 0, [0x40] = 0, [0x41] = 0, [0x42] = 0, [0x43] = 0,
    [0x44] = 0, [0x45] = 0, [0x46] = 0, [0x47] = '7', [0x48] = '8',
    [0x49] = '9', [0x4A] = '-', [0x4B] = '4', [0x4C] = '5', [0x4D] = '6',
    [0x4E] = '+', [0x4F] = '1', [0x50] = '2', [0x51] = '3', [0x52] = '0',
    [0x53] = '.',
};

static const char keymap_shift[128] = {
    [0x01] = 0x1B, [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$',
    [0x06] = '%', [0x07] = '^', [0x08] = '&', [0x09] = '*', [0x0A] = '(',
    [0x0B] = ')', [0x0C] = '_', [0x0D] = '+', [0x0E] = 0x08, [0x0F] = '\t',
    [0x10] = 'Q', [0x11] = 'W', [0x12] = 'E', [0x13] = 'R', [0x14] = 'T',
    [0x15] = 'Y', [0x16] = 'U', [0x17] = 'I', [0x18] = 'O', [0x19] = 'P',
    [0x1A] = '{', [0x1B] = '}', [0x1C] = '\n', [0x1D] = 0, [0x1E] = 'A',
    [0x1F] = 'S', [0x20] = 'D', [0x21] = 'F', [0x22] = 'G', [0x23] = 'H',
    [0x24] = 'J', [0x25] = 'K', [0x26] = 'L', [0x27] = ':', [0x28] = '"',
    [0x29] = '~', [0x2A] = 0, [0x2B] = '|', [0x2C] = 'Z', [0x2D] = 'X',
    [0x2E] = 'C', [0x2F] = 'V', [0x30] = 'B', [0x31] = 'N', [0x32] = 'M',
    [0x33] = '<', [0x34] = '>', [0x35] = '?', [0x36] = 0, [0x37] = '*',
    [0x38] = 0, [0x39] = ' ', [0x3A] = 0, [0x3B] = 0, [0x3C] = 0, [0x3D] = 0,
    [0x3E] = 0, [0x3F] = 0, [0x40] = 0, [0x41] = 0, [0x42] = 0, [0x43] = 0,
    [0x44] = 0, [0x45] = 0, [0x46] = 0, [0x47] = '7', [0x48] = '8',
    [0x49] = '9', [0x4A] = '-', [0x4B] = '4', [0x4C] = '5', [0x4D] = '6',
    [0x4E] = '+', [0x4F] = '1', [0x50] = '2', [0x51] = '3', [0x52] = '0',
    [0x53] = '.',
};

static int shift_down;
static int ctrl_down;
static int alt_down;
static int caps_lock;
/* The marker byte 0xFF never occurs in the printable range, so one full byte
 * carries arrow keys, function keys and Alt+F1 as marker plus code. */
#define KEY_BUFFER_SIZE 64
static u8 key_buffer[KEY_BUFFER_SIZE];
static volatile u32 key_head;
static volatile u32 key_tail;

static inline u32 irq_save_flags(void)
{
    u32 flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static inline void irq_restore_flags(u32 flags)
{
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory");
}

void pic_mask(u32 irq)
{
    u16 port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    u8 bit = (u8)(1u << (irq & 7));
    outb(port, (u8)(inb(port) | bit));
}

void pic_unmask(u32 irq)
{
    u16 port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    u8 bit = (u8)(1u << (irq & 7));
    if (irq >= 8)
        pic_unmask(2);
    outb(port, (u8)(inb(port) & ~bit));
}

void irq_eoi(u32 irq)
{
    if (irq >= 8)
        outb(PIC2_CMD, 0x20);
    outb(PIC1_CMD, 0x20);
}

int irq_register(u32 irq, int (*fn)(void *ctx), void *ctx)
{
    u32 flags;

    if (irq >= 16 || irq == 0 || irq == 1 || !fn)
        return -1;
    flags = irq_save_flags();
    handlers[irq] = fn;
    handler_ctx[irq] = ctx;
    pic_unmask(irq);
    irq_restore_flags(flags);
    return 0;
}

void kbd_push(int key)
{
    u32 flags = irq_save_flags();

    if (key >= KEY_UP && key <= KEY_F5) {
        u32 next = (key_head + 1u) % KEY_BUFFER_SIZE;
        u32 next2 = (next + 1u) % KEY_BUFFER_SIZE;
        if (next2 != key_tail) {
            key_buffer[key_head] = KEY_MARK;
            key_buffer[next] = (u8)(key - KEY_UP);
            key_head = next2;
        }
        irq_restore_flags(flags);
        return;
    }
    u32 next = (key_head + 1u) % KEY_BUFFER_SIZE;
    if (next != key_tail) {
        key_buffer[key_head] = (u8)(key & 0xFF);
        key_head = next;
    }
    irq_restore_flags(flags);
}

/* Arrow keys, numpad Enter and Alt+F1 do not fit in a byte with the printable
 * ASCII range, so the buffer stores a marker followed by a small code;
 * kbd_get expands that pair back. */

static void kbd_irq(void)
{
    static int extended;
    u8 scancode = inb(KBD_DATA);
    u8 make;
    char c;

    /* The 0xE0 prefix marks the extended set: the next byte is the same make
     * code as an older key but means something else. Break codes carry the
     * prefix too, so the flag has to survive them. */
    if (scancode == 0xE0) {
        extended = 1;
        return;
    }

    if (scancode & 0x80) {
        make = (u8)(scancode & 0x7F);
        if (make == 0x1D)
            ctrl_down = 0;
        else if (make == 0x38)
            alt_down = 0;
        else if (!extended && (make == 0x2A || make == 0x36))
            shift_down = 0;
        extended = 0;
        return;
    }

    if (extended) {
        switch (scancode) {
        case 0x1D: ctrl_down = 1; break;         /* right Ctrl */
        case 0x38: alt_down = 1; break;          /* right Alt */
        case 0x1C: kbd_push(KEY_ENTER); break;   /* numpad Enter */
        case 0x35: kbd_push('/'); break;         /* numpad slash */
        case 0x48: kbd_push(KEY_UP); break;
        case 0x4B: kbd_push(KEY_LEFT); break;
        case 0x4D: kbd_push(KEY_RIGHT); break;
        case 0x50: kbd_push(KEY_DOWN); break;
        default: break;
        }
        extended = 0;
        return;
    }

    switch (scancode) {
    case 0x2A:
    case 0x36:
        shift_down = 1;
        return;
    case 0x1D:
        ctrl_down = 1;
        return;
    case 0x38:
        alt_down = 1;
        return;
    case 0x3A:
        caps_lock = !caps_lock;
        return;
    case 0x3B:
        kbd_push(alt_down ? KEY_ALT_F1 : KEY_ESC);
        return;
    case 0x3C:
        kbd_push(KEY_F2);
        return;
    case 0x3D:
        kbd_push(KEY_F3);
        return;
    case 0x3E:
        kbd_push(KEY_F4);
        return;
    case 0x3F:
        kbd_push(KEY_F5);
        return;
    default:
        break;
    }

    c = shift_down ? keymap_shift[scancode] : keymap[scancode];
    if (!c)
        return;

    /* Letters are the one place CapsLock and Shift combine: either alone
     * gives the uppercase form, both together cancel back to lowercase. */
    if (c >= 'a' && c <= 'z') {
        if (caps_lock ^ shift_down)
            c = (char)(c - 'a' + 'A');
    } else if (c >= 'A' && c <= 'Z') {
        if (!(caps_lock ^ shift_down))
            c = (char)(c - 'A' + 'a');
    }

    if (ctrl_down) {
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 1);
        else if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 1);
        else if (c == '[' || c == '{')
            c = 0x1B;
        else if (c == '\\' || c == '|')
            c = 0x1C;
        else if (c == ']' || c == '}')
            c = 0x1D;
        else if (c == '^' || c == '~' || c == '6')
            c = 0x1E;
        else if (c == '_' || c == '-')
            c = 0x1F;
        else if (c == ' ' || c == '@')
            c = 0;
        if (!c)
            return;
    } else if (alt_down) {
        /* Alt alone is an escape prefix on this layout; Alt+F1 was handled
         * above. Do not turn Alt+letter into a printable character. */
        return;
    }
    kbd_push(c);
}

static int kbd_get_full(void)
{
    u32 flags = irq_save_flags();
    int result = 0;

    if (key_tail == key_head)
        goto out;
    u8 c = key_buffer[key_tail];
    key_tail = (key_tail + 1u) % KEY_BUFFER_SIZE;
    if (c == KEY_MARK) {
        if (key_tail == key_head)
            goto out;
        u8 code = key_buffer[key_tail];
        key_tail = (key_tail + 1u) % KEY_BUFFER_SIZE;
        if (code <= (u8)(KEY_F5 - KEY_UP))
            result = KEY_UP + (int)code;
    } else {
        result = c;
    }
out:
    irq_restore_flags(flags);
    return result;
}

int kbd_get(void)
{
    int key = kbd_get_full();
    return key;
}

int kbd_wait(void)
{
    for (;;) {
        int key = kbd_get();
        if (key)
            return key;
        __asm__ volatile("sti; hlt");
    }
}

void irq_init(void)
{
    int i;
    for (i = 0; i < 16; i++) {
        handlers[i] = 0;
        handler_ctx[i] = 0;
    }
    ticks = 0;
    resched = 0;

    outb(PIC1_CMD, 0x11);
    outb(PIC2_CMD, 0x11);
    outb(PIC1_DATA, 0x20);
    outb(PIC2_DATA, 0x28);
    outb(PIC1_DATA, 0x04);
    outb(PIC2_DATA, 0x02);
    outb(PIC1_DATA, 0x01);
    outb(PIC2_DATA, 0x01);
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);

    handlers[0] = 0;
}

static int timer_handler(void *ctx)
{
    (void)ctx;
    ticks++;
    if ((ticks % 5) == 0)
        resched = 1;
    return 0;
}

void timer_init(void)
{
    u32 divisor = 1193182u / 1000u;
    outb(PIT_CMD, 0x36);
    outb(PIT_CH0, (u8)(divisor & 0xFF));
    outb(PIT_CH0, (u8)((divisor >> 8) & 0xFF));
    handlers[0] = timer_handler;
    pic_unmask(2);
    pic_unmask(0);
}

u32 timer_ticks(void)
{
    return ticks;
}

u32 timer_uptime_ms(void)
{
    return ticks;
}

void timer_wait_ms(u32 ms)
{
    u32 start = ticks;
    while (ticks - start < ms)
        __asm__ volatile("sti; hlt");
}

void keyboard_init(void)
{
    u32 guard = 100000;
    while (guard-- && (inb(KBD_STATUS) & 1))
        inb(KBD_DATA);
    pic_unmask(1);
}

void irq_dispatch(u32 irq, struct regs *r)
{
    (void)r;
    if (irq == 1)
        kbd_irq();
    else if (irq < 16 && handlers[irq])
        handlers[irq](handler_ctx[irq]);
    irq_eoi(irq);
}

int sched_resched_pending(void)
{
    if (!resched)
        return 0;
    resched = 0;
    return 1;
}
