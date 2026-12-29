/* main.c -- the `creator` executable's command line.
 *
 * Usage:
 *   creator --game-dir DIR [--out-dir DIR] [--script FILE | --reference]
 *
 *   --game-dir DIR   where the original Drakkhen files live (required)
 *   --out-dir DIR    where PERSO.SAV (+ OBJET/ACTIV.SAV) are written
 *                    (default: the current directory)
 *   --script FILE    scripted mode: build the party from FILE, no window
 *   --reference      scripted mode with the built-in reference party
 *                    (NIKKY/ROMUALD/MALIKA/WILLOW -- the verification
 *                    script that reproduces the user's save exactly)
 *
 * With neither --script nor --reference, the interactive creation UI
 * runs (SDL2 window; the stub platform build cannot show it).
 *
 * Script file format: one character per line, `#` comments and blank
 * lines ignored:
 *   <class> <sex> <name> <spins> <a0> <a1> <a2> <a3> <a4>
 * class: fighter | scout | mage | priest (or the mask 1 | 2 | 4 | 8)
 * sex:   m | f
 * name:  up to 10 characters, A-Z/0-9/'-'/'.' only
 *        (no spaces, no lowercase -- as in the UI)
 * spins: rand() calls the original's UI loops consumed before this
 *        character's stat rolls (see creator.h)
 * a0..a4: the stat assignment: for stat slot 0..4, the index into
 *         the five assignable rolled values (a permutation of 0..4)
 * Exactly four character lines are required.
 *
 * Exit codes: 0 success, 1 user abort (ESC in the interactive UI),
 * 2 usage error, 3 runtime failure.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/creator.h"
#include "drakkhen/platform.h"
#include "drakkhen/records.h"

/* The reference party: the user's real save, with the RNG spin
 * counts recovered by brute-forcing the fixed LCG sequence (see
 * README.md).  Running --reference must produce a PERSO.SAV
 * byte-identical to tests/data/PERSO.SAV. */
static const dk_creator_script_t dk_reference_script = {
    {
        { 1, true, "NIKKY", 203, { 1, 3, 0, 2, 4 } },
        { 2, false, "ROMUALD", 222, { 0, 3, 4, 1, 2 } },
        { 4, true, "MALIKA", 730, { 1, 0, 3, 4, 2 } },
        { 8, false, "WILLOW", 591, { 0, 1, 4, 2, 3 } },
    }
};

/* True when a save trio member already exists in out_dir
 * (either case spelling).  -1 when a path cannot be built. */
static int existing_save_in(const char *out_dir)
{
    static const char *const names[] = {
        "PERSO.SAV", "perso.sav", "OBJET.SAV", "objet.sav",
        "ACTIV.SAV", "activ.sav"
    };
    size_t i;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char path[DRAK_PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s/%s",
                         out_dir, names[i]);
        if (n < 0 || (size_t)n >= sizeof(path))
            return -1;
        if (drak_path_exists_utf8(path))
            return 1;
    }
    return 0;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s --game-dir DIR [--out-dir DIR] "
            "[--script FILE | --reference]\n"
            "  --game-dir DIR   original Drakkhen game files\n"
            "  --out-dir DIR    where to write the saves (default: .)\n"
            "  --script FILE    scripted mode (no window)\n"
            "  --reference      scripted mode, reference party\n",
            prog);
}

static int parse_class(const char *s, uint8_t *mask_out)
{
    if (strcmp(s, "fighter") == 0 || strcmp(s, "1") == 0) {
        *mask_out = 1;
        return 0;
    }
    if (strcmp(s, "scout") == 0 || strcmp(s, "2") == 0) {
        *mask_out = 2;
        return 0;
    }
    if (strcmp(s, "mage") == 0 || strcmp(s, "magician") == 0 ||
        strcmp(s, "4") == 0) {
        *mask_out = 4;
        return 0;
    }
    if (strcmp(s, "priest") == 0 || strcmp(s, "8") == 0) {
        *mask_out = 8;
        return 0;
    }
    return -1;
}

/* Parse one script line into *out.  Returns 0 on success, -1 on a
 * malformed line. */
static int parse_line(const char *line, dk_creator_script_char_t *out)
{
    char cls[32], sex[8], name[64], spins_tok[32], extra;
    char a_tok[5][32];
    unsigned long spins;
    unsigned a[5];
    int n;
    size_t i;

    /* Spins and the assignment indices are read as tokens and
     * validated digit by digit (spins; 
     * assignments): %u silently wrapped "-1" to 4294967295 and
     * 4294967296 to 0, so a corrupt assignment token was
     * accepted as a valid index (and overflow in sscanf is
     * undefined behaviour).  A trailing tenth token is also
     * rejected. */
    n = sscanf(line, "%31s %7s %63s %31s %31s %31s %31s %31s %31s %c",
               cls, sex, name, spins_tok, a_tok[0], a_tok[1],
               a_tok[2], a_tok[3], a_tok[4], &extra);
    if (n != 9)
        return -1;
    for (n = 0; n < 5; n++) {
        unsigned v = 0;
        for (i = 0; a_tok[n][i] != '\0'; i++) {
            if (a_tok[n][i] < '0' || a_tok[n][i] > '9')
                return -1;
            v = v * 10u + (unsigned)(a_tok[n][i] - '0');
            if (v > 4u)
                return -1;
        }
        a[n] = v;
    }
    spins = 0;
    for (i = 0; spins_tok[i] != '\0'; i++) {
        if (spins_tok[i] < '0' || spins_tok[i] > '9')
            return -1;
        /* Reject before multiplying: where unsigned long is
         * 32 bits (Windows), 4294967296 wrapped to 0 and the
         * old post-multiply check could never fire. */
        if (spins >
            (4294967295ul -
             (unsigned long)(spins_tok[i] - '0')) /
                10ul)
            return -1;
        spins = spins * 10ul + (unsigned long)(spins_tok[i] - '0');
    }
    if (parse_class(cls, &out->class_mask) != 0)
        return -1;
    if (strcmp(sex, "f") == 0 || strcmp(sex, "female") == 0)
        out->female = true;
    else if (strcmp(sex, "m") == 0 || strcmp(sex, "male") == 0)
        out->female = false;
    else
        return -1;
    if (strlen(name) > 10)
        return -1;
    /* Validate here what dk_creator_build_party
     * would reject later (name charset A-Z/0-9/'-'/'.', as
     * the interactive name entry accepts, and a stat
     * assignment that is a permutation of 0..4).  These
     * used to parse cleanly, then fail as a generic
     * "scripted creation failed" (exit 3) instead of a
     * malformed-script usage error (exit 2). */
    for (i = 0; name[i] != '\0'; i++) {
        char c = name[i];
        if (!((c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '.'))
            return -1;
    }
    {
        unsigned seen = 0;
        for (n = 0; n < 5; n++) {
            if (seen & (1u << a[n]))
                return -1;
            seen |= 1u << a[n];
        }
    }
    strcpy(out->name, name);
    out->spins = (uint32_t)spins;
    for (n = 0; n < 5; n++) {
        if (a[n] > 4)
            return -1;
        out->assign[n] = (uint8_t)a[n];
    }
    return 0;
}

static int load_script(const char *path, dk_creator_script_t *script)
{
    FILE *f = drak_fopen_utf8(path, "r");
    char line[256];
    int count = 0;
    size_t total = 0;

    if (!f) {
        fprintf(stderr, "creator: cannot open script '%s'\n", path);
        return -1;
    }
    memset(script, 0, sizeof(*script));
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        /* A script is four short lines plus comments; bound
         * the total input so an endless file (a device, or a
         * comment with no newline) cannot loop forever. */
        total += strlen(line);
        if (total > 1024u * 1024u) {
            fprintf(stderr, "creator: script too large\n");
            fclose(f);
            return -1;
        }
        while (*p == ' ' || *p == '\t')
            p++;
        /* An over-long line must not have its tail
         * parsed as a fresh character line (a >255-char comment
         * could smuggle a character in its tail).  Skip an
         * over-long comment/blank whole; an over-long character
         * line is malformed. */
        if (!strchr(line, '\n') && !feof(f)) {
            int ch;
            int comment = (*p == '\0' || *p == '#');
            do {
                ch = fgetc(f);
                if (++total > 1024u * 1024u) {
                    fprintf(stderr, "creator: script too large\n");
                    fclose(f);
                    return -1;
                }
            } while (ch != EOF && ch != '\n');
            if (comment)
                continue;
            fprintf(stderr, "creator: script line too long\n");
            fclose(f);
            return -1;
        }
        if (*p == '\0' || *p == '\n' || *p == '#')
            continue;
        if (count >= DK_PARTY_SIZE) {
            fprintf(stderr, "creator: script has more than %d "
                            "characters\n",
                    DK_PARTY_SIZE);
            fclose(f);
            return -1;
        }
        if (parse_line(p, &script->chars[count]) != 0) {
            fprintf(stderr, "creator: malformed script line: %s",
                    line);
            fclose(f);
            return -1;
        }
        /* Duplicate names and duplicate
         * (sex, class) pairs are malformed scripts (the
         * interactive UI forbids both), not runtime
         * failures; see parse_line. */
        {
            int j;
            for (j = 0; j < count; j++) {
                if (strcmp(script->chars[j].name,
                           script->chars[count].name) == 0 ||
                    (script->chars[j].female ==
                         script->chars[count].female &&
                     script->chars[j].class_mask ==
                         script->chars[count].class_mask)) {
                    fprintf(stderr,
                            "creator: duplicate name or "
                            "sex/class in script line: %s",
                            line);
                    fclose(f);
                    return -1;
                }
            }
        }
        count++;
    }
    fclose(f);
    if (count != DK_PARTY_SIZE) {
        fprintf(stderr, "creator: script has %d characters, need %d\n",
                count, DK_PARTY_SIZE);
        return -1;
    }
    return 0;
}

/* Value for an option that takes one: the next argv token, or
 * NULL (with a named error) when it is missing or is another
 * option -- the engine executable's rule (this CLI
 * used to report a trailing "--game-dir" as an unknown argument
 * and swallow "--reference" as a directory name).  Paths
 * beginning with "--" must be spelled with a directory prefix. */
static const char *option_value(int argc, char **argv, int *i,
                                const char *opt)
{
    if (*i + 1 >= argc || argv[*i + 1][0] == '\0' ||
        strncmp(argv[*i + 1], "--", 2) == 0) {
        fprintf(stderr, "creator: %s requires a value\n", opt);
        return NULL;
    }
    return argv[++*i];
}

int main(int argc, char **argv)
{
    drak_utf8_argv(&argc, &argv); /* UTF-8 paths */
    const char *game_dir = NULL;
    const char *out_dir = ".";
    const char *script_path = NULL;
    bool reference = false;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--game-dir") == 0) {
            game_dir = option_value(argc, argv, &i, "--game-dir");
            if (!game_dir) {
                usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[i], "--out-dir") == 0) {
            out_dir = option_value(argc, argv, &i, "--out-dir");
            if (!out_dir) {
                usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[i], "--script") == 0) {
            script_path = option_value(argc, argv, &i, "--script");
            if (!script_path) {
                usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[i], "--reference") == 0) {
            reference = true;
        } else if (strcmp(argv[i], "--help") == 0 ||
                   strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "creator: unknown argument '%s'\n",
                    argv[i]);
            usage(argv[0]);
            return 2;
        }
    }
    if (!game_dir) {
        fprintf(stderr, "creator: --game-dir is required\n");
        usage(argv[0]);
        return 2;
    }
    if (script_path && reference) {
        fprintf(stderr, "creator: --script and --reference conflict\n");
        return 2;
    }

    if (script_path || reference) {
        dk_creator_script_t script;
        int rc;
        if (reference) {
            script = dk_reference_script;
        } else if (load_script(script_path, &script) != 0) {
            return 2;
        }
        if (existing_save_in(out_dir) > 0)
            fprintf(stderr,
                    "creator: warning: replacing the existing "
                    "party in %s (PERSO.SAV, OBJET.SAV and "
                    "ACTIV.SAV); there is no undo\n", out_dir);
        rc = dk_creator_run_scripted(game_dir, out_dir, &script);
        if (rc != 0) {
            fprintf(stderr, "creator: scripted creation failed\n");
            return 3;
        }
        printf("creator: wrote PERSO.SAV to %s\n", out_dir);
        return 0;
    }

    {
        int rc;
        /* Standalone Creation overwrites the party in the
         * output folder when it finishes, exactly as the
         * launcher's Creation does -- but this executable
         * used to do it with no warning at all, so a stray
         * double-click on Character Creator could silently
         * destroy a party in progress.  Warn and ask first,
         * as the launcher does; anything but y/Y cancels. */
        int existing = existing_save_in(out_dir);
        if (existing < 0) {
            fprintf(stderr,
                    "creator: output folder path is too long\n");
            return 3;
        }
        if (existing) {
            char line[64];
            printf("Warning: Creation will replace the "
                   "existing party in %s (PERSO.SAV, "
                   "OBJET.SAV and ACTIV.SAV) when you finish. "
                   "There is no undo -- back those three "
                   "files up first if you want to keep that "
                   "party.\n", out_dir);
            printf("Type y then Enter to continue, anything "
                   "else to cancel: ");
            fflush(stdout);
            if (!fgets(line, sizeof(line), stdin) ||
                !((line[0] == 'y' || line[0] == 'Y') &&
                  (line[1] == '\n' || line[1] == '\r' ||
                   line[1] == '\0'))) {
                printf("Creation cancelled; existing party "
                       "kept.\n");
                return 1;
            }
        }
        rc = dk_creator_run_interactive(game_dir, out_dir);
        if (rc == 0) {
            printf("creator: party created and saved to %s\n",
                   out_dir);
            return 0;
        }
        if (rc == 1) {
            printf("creator: aborted\n");
            return 1;
        }
        fprintf(stderr, "creator: failed (missing game files?)\n");
        return 3;
    }
}
