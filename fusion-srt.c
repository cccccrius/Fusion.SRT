#define _GNU_SOURCE
/* Fusion SRT : réencodage vidéo avec incrustation de sous-titres (GTK 3) */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "gtkmin.h"
#include "icon_png.h"

enum { GLOBAL, STYLE, VCODEC, SVT, CRF, PRESET, PIXFMT, ACODEC, ABITRATE, EXTRA, OUTPUT, NF };
static const struct { const char *key, *label, *def; } F[NF] = {
    {"global", "Options générales", "-loglevel error -stats"},
    {"style", "Style des sous-titres (force_style)",
     "Fontsize=12,OutlineColour=&H4D000000,BorderStyle=3,Outline=3,Shadow=0,MarginV=20"},
    {"vcodec", "Codec vidéo (-c:v)", "libsvtav1"},
    {"svt", "Paramètres SVT-AV1 (-svtav1-params)", "tune=0"},
    {"crf", "Qualité (-crf)", "40"},
    {"preset", "Preset (-preset)", "4"},
    {"pixfmt", "Format de pixel (-pix_fmt)", "yuv420p10le"},
    {"acodec", "Codec audio (-c:a)", "libmp3lame"},
    {"abitrate", "Débit audio (-b:a)", "64k"},
    {"extra", "Options supplémentaires", ""},
    {"output", "Fichier de sortie ({nom} = vidéo)", "subbed_{nom}_av1.mp4"},
};

static GtkWidget *win, *notebook, *video_e, *subs_e, *subs_b, *subs_cb, *opt_e[NF], *subs_l, *cmd_v, *go_b, *stop_b, *open_b, *bar, *prog_l, *log_v;
static char *appdir, *ffmpeg;
static pid_t child;
static pid_t inst_pid;      /* installation de ffmpeg en cours */
static int then_merge;      /* fusionner dès que ffmpeg est installé */
static char *confirmed_out; /* remplacement déjà accepté pour ce fichier */
static char *last_output;   /* dernière vidéo générée avec succès */
static void on_go(GtkWidget *w, gpointer d);
static void start_install(void);
static int err_fd = -1, eof_seen, exit_status, exited, stopped;
static char *part, *final_out, *tmpdir, *tmpsub;
static double total;
static char line[4096];
static size_t llen;

typedef struct { char **v; int n; } Args;
static void push(Args *a, const char *s) {
    a->v = realloc(a->v, sizeof(char *) * (a->n + 2));
    a->v[a->n++] = g_strdup(s);
    a->v[a->n] = NULL;
}
static int push_words(Args *a, const char *s, char **why) {
    int n = 0; char **w = NULL;
    char *t = g_strstrip(g_strdup(s));
    int ok = 1;
    if (*t) {
        if (g_shell_parse_argv(t, &n, &w, NULL)) for (int i = 0; i < n; i++) push(a, w[i]);
        else { ok = 0; *why = g_strdup_printf("Guillemets non fermés : %s", s); }
    }
    g_strfreev(w); g_free(t);
    return ok;
}
static void free_args(Args *a) { g_strfreev(a->v); a->v = NULL; a->n = 0; }

static char *field(GtkWidget *e) { return g_strstrip(g_strdup(gtk_entry_get_text(e))); }

static char *replace_all(const char *s, const char *what, const char *by) {
    char *out = g_strdup("");
    const char *p;
    while ((p = strstr(s, what))) {
        char *next = g_strdup_printf("%s%.*s%s", out, (int)(p - s), s, by);
        g_free(out); out = next; s = p + strlen(what);
    }
    char *last = g_strdup_printf("%s%s", out, s);
    g_free(out);
    return last;
}

static int same_file(const char *a, const char *b) {
    struct stat x, y;
    if (strcmp(a, b) == 0) return 1;
    return stat(a, &x) == 0 && stat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

static int build(Args *a, char **video, char **subs, char **out, char **why) {
    char *v = field(video_e), *s = field(subs_e), *o[NF];
    for (int i = 0; i < NF; i++) o[i] = field(opt_e[i]);
    int use_subs = subs_cb ? gtk_toggle_button_get_active(subs_cb) : 1;
    int ok = 0;
    *video = *subs = *out = NULL;
    if (!*v) { *why = g_strdup("Choisissez une vidéo."); goto end; }
    *video = g_canonicalize_filename(v, NULL);
    if (!g_file_test(*video, 1)) { *why = g_strdup_printf("Vidéo introuvable : %s", *video); goto end; }
    char *dir = g_path_get_dirname(*video);
    if (use_subs && *s) {
        char *p = g_canonicalize_filename(s, dir);
        if (g_file_test(p, 1)) *subs = p; else g_free(p);
    }
    char *stem = g_path_get_basename(*video), *dot = strrchr(stem, '.');
    if (dot && dot != stem) *dot = 0;
    char *name = replace_all(o[OUTPUT], "{nom}", stem);
    if (!*name) { *why = g_strdup("Le nom du fichier de sortie est vide."); goto end; }
    *out = g_canonicalize_filename(name, dir);
    if (same_file(*out, *video)) { *why = g_strdup("La sortie ne peut pas être la vidéo d'origine."); goto end; }

    push(a, ffmpeg); push(a, "-y"); push(a, "-nostdin");
    if (!push_words(a, o[GLOBAL], why)) goto end;
    push(a, "-i"); push(a, *video);
    if (*subs) {
        const char *ext = strrchr(*subs, '.');
        const char *suffix = ext && (!strcasecmp(ext, ".ass") || !strcasecmp(ext, ".ssa") || !strcasecmp(ext, ".vtt")) ? ext : ".srt";
        g_free(tmpsub); tmpsub = g_strdup_printf("subs%s", suffix);
        if (strchr(o[STYLE], '\'')) { *why = g_strdup("Le style ne doit pas contenir d'apostrophe."); goto end; }
        char *flt = *o[STYLE] ? g_strdup_printf("subtitles=%s:force_style='%s'", tmpsub, o[STYLE])
                              : g_strdup_printf("subtitles=%s", tmpsub);
        push(a, "-filter_complex"); push(a, flt); g_free(flt);
    }
    static const struct { const char *flag; int i; } M[] = {{"-c:v", VCODEC}, {"-svtav1-params", SVT}, {"-crf", CRF},
        {"-preset", PRESET}, {"-pix_fmt", PIXFMT}, {"-c:a", ACODEC}, {"-b:a", ABITRATE}};
    for (int k = 0; k < 7; k++) {
        if (!*o[M[k].i] || (M[k].i == SVT && strcmp(o[VCODEC], "libsvtav1"))) continue;
        push(a, M[k].flag); push(a, o[M[k].i]);
    }
    if (!push_words(a, o[EXTRA], why)) goto end;
    ok = 1;
end:
    g_free(v); g_free(s);
    for (int i = 0; i < NF; i++) g_free(o[i]);
    return ok;
}

static char *command_text(const Args *a, const char *out) {
    char *text = g_strdup("");
    for (int i = 0; i <= a->n; i++) {
        const char *w = i < a->n ? a->v[i] : out;
        int plain = *w && strspn(w, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_./:=") == strlen(w);
        char *q = plain ? g_strdup(w) : g_shell_quote(w);
        char *next = g_strdup_printf("%s%s%s", text, *text ? " " : "", q);
        g_free(text); g_free(q); text = next;
    }
    return text;
}

static void set_view(GtkWidget *view, const char *text) {
    char *u = g_utf8_make_valid(text, -1);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(view), u, -1);
    g_free(u);
}

static void log_line(const char *text) {
    if (!log_v || !text) return;
    void *b = gtk_text_view_get_buffer(log_v);
    GtkTextIter it;
    char *u = g_utf8_make_valid(text, -1);
    gtk_text_buffer_get_end_iter(b, &it); gtk_text_buffer_insert(b, &it, u, -1);
    gtk_text_buffer_get_end_iter(b, &it); gtk_text_buffer_insert(b, &it, "\n", -1);
    g_free(u);
}

static void refresh(void) {
    Args a = {0}; char *video, *subs, *out, *why = NULL;
    if (build(&a, &video, &subs, &out, &why)) {
        char *cmd = command_text(&a, out);
        set_view(cmd_v, cmd); g_free(cmd);
        char *t = subs ? g_strdup_printf("Sous-titres : %s", subs)
                       : g_strdup("Fichier de sous-titres absent : réencodage SANS sous-titres.");
        gtk_label_set_text(subs_l, t); g_free(t);
    } else {
        set_view(cmd_v, why); gtk_label_set_text(subs_l, "");
    }
    free_args(&a); g_free(video); g_free(subs); g_free(out); g_free(why);
}

static void on_subs_toggle(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    int active = gtk_toggle_button_get_active(subs_cb);
    gtk_button_set_label(go_b, active ? "Fusionner" : "Réencoder");
    gtk_widget_set_sensitive(subs_e, active);
    gtk_widget_set_sensitive(subs_b, active);
    refresh();
}

static void handle_line(void) {
    line[llen] = 0; llen = 0;
    char *s = line;
    while (*s == ' ') s++;
    if (!*s || !strncmp(s, "Svt[info]", 9)) return;
    if (!strncmp(s, "frame=", 6) || !strncmp(s, "size=", 5) || strstr(s, "time=")) {
        char *t = strstr(s, "time=");
        int h, m; double sec;
        if (t && total > 0 && sscanf(t + 5, "%d:%d:%lf", &h, &m, &sec) == 3) {
            double f = (h * 3600 + m * 60 + sec) / total;
            gtk_progress_bar_set_fraction(bar, f < 0 ? 0 : f > 1 ? 1 : f);
        }
        if (prog_l) {
            char *u = g_utf8_make_valid(s, -1);
            gtk_label_set_text(prog_l, u);
            g_free(u);
        }
        return;
    }
    log_line(s);
}

static void cleanup(void) {
    if (part) unlink(part);
    if (tmpdir) {
        char *p = g_build_filename(tmpdir, tmpsub ? tmpsub : "subs.srt", NULL);
        unlink(p); g_free(p); rmdir(tmpdir);
    }
    g_free(part); g_free(tmpdir); part = tmpdir = NULL;
}

static void finish(void) {
    if (!eof_seen || !exited) return;
    if (llen) handle_line();
    char *msg;
    if (stopped) {
        msg = g_strdup("Fusion arrêtée.");
        if (prog_l) gtk_label_set_text(prog_l, "Fusion arrêtée.");
    } else if (WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 0 && rename(part, final_out) == 0) {
        msg = g_strdup_printf("Terminé : %s", final_out);
        g_free(last_output);
        last_output = g_strdup(final_out);
        gtk_progress_bar_set_fraction(bar, 1.0);
        if (prog_l) gtk_label_set_text(prog_l, "Encodage terminé.");
        gtk_widget_set_sensitive(open_b, 1);
    } else {
        msg = g_strdup("Échec de ffmpeg : voir la console ci-dessous.");
        if (prog_l) gtk_label_set_text(prog_l, "Échec de ffmpeg.");
    }
    log_line(msg); g_free(msg);
    cleanup();
    child = 0;
    gtk_widget_set_sensitive(go_b, 1); gtk_widget_set_sensitive(stop_b, 0);
}

static gboolean on_output(int fd, int cond, gpointer d) {
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof buf);
    (void)cond; (void)d;
    if (n <= 0) { close(fd); err_fd = -1; eof_seen = 1; finish(); return 0; }
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == '\r' || buf[i] == '\n') handle_line();
        else if (llen < sizeof line - 1) line[llen++] = buf[i];
    }
    return 1;
}
static void on_exit_child(pid_t pid, int status, gpointer d) {
    (void)pid; (void)d; exit_status = status; exited = 1; finish();
}

#ifdef KDE
#ifndef KDIALOG
#define KDIALOG "/usr/bin/kdialog"
#endif
static int has_kdialog(void) { return g_file_test(KDIALOG, 8); }

static int kdialog_run(const char *kind, const char *text) {
    char *argv[] = {KDIALOG, "--title", "Fusion SRT", (char *)kind, (char *)text, NULL};
    int st = 1;
    g_spawn_sync(NULL, argv, NULL, 0, NULL, NULL, NULL, NULL, &st, NULL);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static int chooser_fd;
static GtkWidget *chooser_target;
static void on_chooser_done(pid_t pid, int status, gpointer d) {
    char buf[8192];
    ssize_t n = read(chooser_fd, buf, sizeof buf - 1);
    (void)pid; (void)d;
    close(chooser_fd);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0 && n > 0) {
        if (buf[n - 1] == '\n') n--;
        buf[n] = 0;
        gtk_entry_set_text(chooser_target, buf);
    }
    chooser_target = NULL;
}

static void kdialog_choose(int is_video, const char *dir) {
    const char *filter = is_video
        ? "Vidéos (*.mp4 *.MP4 *.mkv *.MKV *.mov *.MOV *.avi *.webm *.m4v *.ts)\nTous les fichiers (*)"
        : "Sous-titres (*.txt *.srt *.ass *.ssa *.vtt)\nTous les fichiers (*)";
    char *argv[] = {KDIALOG, "--title", is_video ? "Choisir la vidéo" : "Choisir les sous-titres",
                    "--getopenfilename", (char *)dir, (char *)filter, NULL};
    pid_t pid;
    if (chooser_target) return;
    if (g_spawn_async_with_pipes(NULL, argv, NULL, 2, NULL, NULL, &pid, NULL, &chooser_fd, NULL, NULL)) {
        chooser_target = is_video ? video_e : subs_e;
        g_child_watch_add(pid, on_chooser_done, NULL);
    }
}
#endif

static void child_setup(gpointer d) { (void)d; prctl(PR_SET_PDEATHSIG, SIGKILL); }

static void message(const char *text) {
#ifdef KDE
    if (has_kdialog()) { kdialog_run("--error", text); return; }
#endif
    GtkWidget *d = gtk_message_dialog_new(win, 1, 1, 1, "%s", text);
    gtk_dialog_run(d); gtk_widget_destroy(d);
}

static int confirm_replace(const char *out) {
#ifdef KDE
    if (has_kdialog()) {
        char *t = g_strdup_printf("Remplacer le fichier existant ?\n%s", out);
        int yes = kdialog_run("--warningyesno", t);
        g_free(t);
        return yes;
    }
#endif
    GtkWidget *q = gtk_message_dialog_new(win, 1, 2, 4, "Remplacer le fichier existant ?\n%s", out);
    int r = gtk_dialog_run(q); gtk_widget_destroy(q);
    return r == -8;
}

static double probe(const char *video) {
    char *argv[] = {ffmpeg, "-hide_banner", "-i", (char *)video, NULL}, *err = NULL;
    double r = 0; int h, m, st; double s;
    if (g_spawn_sync(NULL, argv, NULL, 0, NULL, NULL, NULL, &err, &st, NULL) && err) {
        char *p = strstr(err, "Duration: ");
        if (p && sscanf(p + 10, "%d:%d:%lf", &h, &m, &s) == 3) r = h * 3600 + m * 60 + s;
    }
    g_free(err);
    return r;
}

static void save_settings(void) {
    void *k = g_key_file_new();
    for (int i = 0; i < NF; i++) g_key_file_set_string(k, "options", F[i].key, gtk_entry_get_text(opt_e[i]));
    char *p = g_build_filename(appdir, "reglages.ini", NULL);
    g_key_file_save_to_file(k, p, NULL);
    g_free(p); g_key_file_free(k);
}

static void on_open(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    if (!last_output || !g_file_test(last_output, 1)) {
        message("Aucune vidéo générée disponible à ouvrir.");
        return;
    }
    GError *err = NULL;
    char *uri = g_filename_to_uri(last_output, NULL, &err);
    if (uri) {
        if (gtk_show_uri_on_window(win, uri, 0, &err)) {
            g_free(uri);
            return;
        }
        g_free(uri);
    }
    if (err) { g_error_free(err); err = NULL; }
    char *argv[] = {"xdg-open", last_output, NULL};
    if (!g_spawn_async_with_pipes(NULL, argv, NULL, 4 /* G_SPAWN_SEARCH_PATH */, NULL, NULL, NULL, NULL, NULL, NULL, &err)) {
        char *msg = g_strdup_printf("Erreur : impossible d'ouvrir la vidéo (%s).", err ? err->message : "xdg-open");
        log_line(msg);
        g_free(msg);
        if (err) g_error_free(err);
    }
}

static void on_go(GtkWidget *w, gpointer d) {
    (void)w;
    Args a = {0}; char *video, *subs, *out, *why = NULL;
    GError *e = NULL;
    int chained = d != NULL;
    if (child || inst_pid) return;
    if (!build(&a, &video, &subs, &out, &why)) { message(why); goto end; }
    if (g_file_test(out, 16) && !(chained && confirmed_out && !strcmp(confirmed_out, out))
        && !confirm_replace(out)) goto end;
    if (!g_file_test(ffmpeg, 1)) {
        if (chained) { message("ffmpeg est toujours introuvable après l'installation."); goto end; }
        g_free(confirmed_out); confirmed_out = g_strdup(out);
        start_install();
        then_merge = inst_pid != 0;
        goto end;
    }
    if (!g_file_test(ffmpeg, 8)) chmod(ffmpeg, 0755);
    tmpdir = g_dir_make_tmp("fusion-srt-XXXXXX", &e);
    if (!tmpdir) { message(e->message); g_error_free(e); goto end; }
    if (subs) {
        char *data = NULL; size_t len = 0;
        char *dst = g_build_filename(tmpdir, tmpsub, NULL);
        int ok = g_file_get_contents(subs, &data, &len, &e) && g_file_set_contents(dst, data, (long)len, &e);
        g_free(data); g_free(dst);
        if (!ok) { message(e->message); g_error_free(e); cleanup(); goto end; }
    }
    g_free(final_out); final_out = g_strdup(out);
    char *dot = strrchr(out, '.'), *slash = strrchr(out, '/');
    part = dot && dot > slash ? g_strdup_printf("%.*s.en-cours%s", (int)(dot - out), out, dot)
                              : g_strdup_printf("%s.en-cours.mp4", out);
    total = probe(video);
    if (!chained) set_view(log_v, "");
    char *cmd = command_text(&a, out);
    log_line(cmd); g_free(cmd);
    log_line(subs ? "Fusion en cours…" : "Fusion en cours, SANS sous-titres…");
    push(&a, part);
    llen = 0; eof_seen = exited = stopped = 0;
    if (!g_spawn_async_with_pipes(tmpdir, a.v, NULL, 2 | 8, child_setup, NULL,
                                  &child, NULL, NULL, &err_fd, &e)) {
        message(e->message); g_error_free(e); child = 0; cleanup(); goto end;
    }
    g_unix_fd_add(err_fd, 1 | 8 | 16, on_output, NULL);
    g_child_watch_add(child, on_exit_child, NULL);
    save_settings();
    gtk_progress_bar_set_fraction(bar, 0);
    if (prog_l) gtk_label_set_text(prog_l, "Démarrage de ffmpeg…");
    gtk_widget_set_sensitive(go_b, 0); gtk_widget_set_sensitive(stop_b, 1);
    gtk_widget_set_sensitive(open_b, 0);
end:
    free_args(&a); g_free(video); g_free(subs); g_free(out); g_free(why);
}

#include "firefox_dl.h"

static GtkWidget *install_b;
static int inst_fd, inst_eof, inst_exited, inst_status, inst_stopped;
static char inst_line[1024];
static size_t inst_len;

static void install_finish(void) {
    if (!inst_eof || !inst_exited) return;
    int ok = !inst_stopped && WIFEXITED(inst_status) && WEXITSTATUS(inst_status) == 0;
    inst_pid = 0;
    if (inst_stopped) log_line("Installation arrêtée.");
    gtk_progress_bar_set_fraction(bar, ok ? 1.0 : 0.0);
    gtk_widget_set_sensitive(go_b, 1); gtk_widget_set_sensitive(stop_b, 0);
    gtk_widget_set_sensitive(install_b, 1);
    refresh();
    int merge = then_merge && ok;
    then_merge = 0;
    if (merge) on_go(NULL, (gpointer)1);
}
static gboolean on_install_output(int fd, int cond, gpointer d) {
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof buf);
    (void)cond; (void)d;
    if (n <= 0) { close(fd); inst_eof = 1; install_finish(); return 0; }
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == '\n') {
            inst_line[inst_len] = 0; inst_len = 0;
            log_line(inst_line);
        } else if (inst_len < sizeof inst_line - 1) inst_line[inst_len++] = buf[i];
    }
    return 1;
}
static void on_install_exit(pid_t pid, int status, gpointer d) {
    (void)pid; (void)d; inst_status = status; inst_exited = 1; install_finish();
}
static gboolean pulse(gpointer d) {
    (void)d;
    if (!inst_pid) return 0;
    gtk_progress_bar_pulse(bar);
    return 1;
}

static void start_install(void) {
    GError *e = NULL;
    if (child || inst_pid) return;
    if (notebook) gtk_notebook_set_current_page(notebook, 0);
    (void)e;
    set_view(log_v, "");
    inst_len = 0; inst_eof = inst_exited = inst_stopped = 0;
    int pfd[2];
    if (pipe(pfd) != 0) {
        log_line("Erreur : pipe() impossible.");
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]); close(pfd[1]);
        log_line("Erreur : fork() impossible.");
        return;
    }
    if (pid == 0) {
        setsid();
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execl("/proc/self/exe", "fusion-srt", "--telecharger-ffmpeg", ffmpeg, (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    inst_pid = pid;
    inst_fd = pfd[0];
    g_unix_fd_add(inst_fd, 1 | 8 | 16, on_install_output, NULL);
    g_child_watch_add(inst_pid, on_install_exit, NULL);
    g_timeout_add(200, pulse, NULL);
    gtk_widget_set_sensitive(go_b, 0); gtk_widget_set_sensitive(stop_b, 1);
    gtk_widget_set_sensitive(install_b, 0);
    if (!g_file_test(ffmpeg, 1))
        log_line("ffmpeg non présent dans ./lib : téléchargement autonome en cours…");
}
static void on_install(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    then_merge = 0;
    start_install();
}

static void on_help(GtkWidget *w, gpointer d) {
    static const char *text =
        "FUSION SRT - 20261226 - CYB9617\n"
        "-prérequis: ffmpeg est téléchargé automatiquement au clic sur « Fusionner » ou via Paramètres -> « Install ffmpeg »\n"
        "-créer un raccourci dans les applis avec le bouton « Créer raccourci » (onglet Paramètres)\n"
        "-pour générer un fichier srt, il faut envoyer la vidéo sur gemini ou grok,\n"
        "en étant connecté, et en demandant: génère un srt français et propose-moi un lien de téléchargement direct\n"
        "-pour récupérer une vidéo, copiez l'url de la vidéo, sur google cherchez \"x downloader\" pour x ou \"facebook downloader\" pour facebook,\n"
        "collez l'url sur le site et téléchargez votre vidéo";
    (void)w; (void)d;
#ifdef KDE
    if (has_kdialog()) { kdialog_run("--msgbox", text); return; }
#endif
    GtkWidget *q = gtk_message_dialog_new(win, 1, 0, 1, "%s", text);
    gtk_dialog_run(q); gtk_widget_destroy(q);
}
static void on_stop(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    if (child && !exited) { stopped = 1; kill(child, SIGKILL); }
    if (inst_pid && !inst_exited) { inst_stopped = 1; kill(-inst_pid, SIGTERM); }
}
static void on_reset(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    for (int i = 0; i < NF; i++) gtk_entry_set_text(opt_e[i], F[i].def);
}
static void on_changed(GtkWidget *w, gpointer d) { (void)w; (void)d; refresh(); }

static void on_browse(GtkWidget *w, gpointer d) {
    int is_video = d != NULL;
    (void)w;
#ifdef KDE
    if (has_kdialog()) {
        const char *now = gtk_entry_get_text(video_e);
        char *start = *now ? g_path_get_dirname(now) : g_strdup(appdir);
        kdialog_choose(is_video, start);
        g_free(start);
        return;
    }
#endif
    GtkWidget *dlg = gtk_file_chooser_dialog_new(is_video ? "Choisir la vidéo" : "Choisir les sous-titres",
        win, 0, "Annuler", -6, "Ouvrir", -3, NULL);
    void *f = gtk_file_filter_new(), *all = gtk_file_filter_new();
    gtk_file_filter_set_name(f, is_video ? "Vidéos" : "Sous-titres");
    const char *v[] = {"*.[mM][pP]4", "*.[mM][kK][vV]", "*.[mM][oO][vV]", "*.avi", "*.webm", "*.m4v", "*.ts", NULL};
    const char *s[] = {"*.txt", "*.srt", "*.ass", "*.ssa", "*.vtt", NULL};
    for (const char **p = is_video ? v : s; *p; p++) gtk_file_filter_add_pattern(f, *p);
    gtk_file_filter_set_name(all, "Tous les fichiers"); gtk_file_filter_add_pattern(all, "*");
    gtk_file_chooser_add_filter(dlg, f); gtk_file_chooser_add_filter(dlg, all);
    const char *cur = gtk_entry_get_text(video_e);
    char *dir = *cur ? g_path_get_dirname(cur) : g_strdup(appdir);
    gtk_file_chooser_set_current_folder(dlg, dir); g_free(dir);
    if (gtk_dialog_run(dlg) == -3) {
        char *name = gtk_file_chooser_get_filename(dlg);
        if (name) gtk_entry_set_text(is_video ? video_e : subs_e, name);
        g_free(name);
    }
    gtk_widget_destroy(dlg);
}

static GtkWidget *short_b;

static char *desktop_exec(const char *path) {
    char *out = malloc(strlen(path) * 5 + 1), *o = out;
    for (const char *p = path; *p; p++) {
        if (strchr("\"`$", *p)) { *o++ = '\\'; *o++ = '\\'; }
        else if (*p == '\\') { *o++ = '\\'; *o++ = '\\'; *o++ = '\\'; }
        else if (*p == '%') *o++ = '%';
        *o++ = *p;
    }
    *o = 0;
    return out;
}

static char *user_shortcut_path(void) {
    return g_build_filename(g_get_user_data_dir(), "applications", "fusion-srt.desktop", NULL);
}

static void refresh_desktop_caches(const char *apps_dir, const char *hicolor_dir) {
    char *a1[] = {"update-desktop-database", (char *)apps_dir, NULL};
    char *a2[] = {"gtk-update-icon-cache", "-f", "-t", (char *)hicolor_dir, NULL};
    char *a3[] = {"kbuildsycoca6", "--noincremental", NULL};
    g_spawn_async_with_pipes(NULL, a1, NULL, 4, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    g_spawn_async_with_pipes(NULL, a2, NULL, 4, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    g_spawn_async_with_pipes(NULL, a3, NULL, 4, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
}

static char *install_user_icon(void) {
    char *hicolor = g_build_filename(g_get_user_data_dir(), "icons", "hicolor", NULL);
    char *apps_icon_dir = g_build_filename(hicolor, "256x256", "apps", NULL);
    g_mkdir_with_parents(apps_icon_dir, 0755);

    char *user_index = g_build_filename(hicolor, "index.theme", NULL);
    if (!g_file_test(user_index, 1) && g_file_test("/usr/share/icons/hicolor/index.theme", 1)) {
        char *idx_data = NULL; size_t idx_len = 0;
        if (g_file_get_contents("/usr/share/icons/hicolor/index.theme", &idx_data, &idx_len, NULL)) {
            g_file_set_contents(user_index, idx_data, (long)idx_len, NULL);
            g_free(idx_data);
        }
    }
    g_free(user_index);

    char *user_icon = g_build_filename(apps_icon_dir, "fusion-srt.png", NULL);
    g_file_set_contents(user_icon, (const char *)icon_png, icon_png_len, NULL);
    chmod(user_icon, 0644);

    char *local_icon = g_build_filename(appdir, "icon.png", NULL);
    g_file_set_contents(local_icon, (const char *)icon_png, icon_png_len, NULL);
    chmod(local_icon, 0644);
    g_free(local_icon);

    char *a_cache[] = {"gtk-update-icon-cache", "-f", "-t", hicolor, NULL};
    g_spawn_async_with_pipes(NULL, a_cache, NULL, 4, NULL, NULL, NULL, NULL, NULL, NULL, NULL);

    g_free(apps_icon_dir);
    g_free(hicolor);
    return user_icon;
}

static void create_user_shortcut_silently(int log_to_console) {
    char *exe = g_file_read_link("/proc/self/exe", NULL);
    if (!exe) return;
    chmod(exe, 0755);
    if (g_file_test(ffmpeg, 1)) chmod(ffmpeg, 0755);

    char *quoted = desktop_exec(exe);
    char *icon_file = install_user_icon();
    char *icon_esc = replace_all(icon_file, "\\", "\\\\");
    char *desktop_text = g_strdup_printf(
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Version=1.0\n"
        "Name=Fusion SRT\n"
        "Comment=Réencoder une vidéo et incruster des sous-titres\n"
        "Exec=\"%s\"\n"
        "Icon=%s\n"
        "Terminal=false\n"
        "Categories=AudioVideo;Video;\n"
        "StartupWMClass=fusion-srt\n",
        quoted, icon_esc);

    GError *e = NULL;
    char *path = user_shortcut_path();
    char *apps_dir = g_path_get_dirname(path);
    char *hicolor = g_build_filename(g_get_user_data_dir(), "icons", "hicolor", NULL);
    g_mkdir_with_parents(apps_dir, 0755);

    if (!g_file_set_contents(path, desktop_text, -1, &e)) {
        if (log_to_console) log_line(e->message);
        g_error_free(e);
    } else {
        chmod(path, 0755);
        refresh_desktop_caches(apps_dir, hicolor);
        if (log_to_console) {
            char *msg = g_strdup_printf("Raccourci et icône générés dans le dossier utilisateur : %s", path);
            log_line(msg);
            g_free(msg);
        }
    }

    g_free(hicolor);
    g_free(apps_dir);
    g_free(path);
    g_free(desktop_text);
    g_free(icon_esc);
    g_free(icon_file);
    free(quoted);
    g_free(exe);
}

static void on_shortcut(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    create_user_shortcut_silently(1);
}

static void on_destroy(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    if (child && !exited) { kill(child, SIGKILL); waitpid(child, NULL, 0); }
    if (inst_pid && !inst_exited) kill(-inst_pid, SIGTERM);
    cleanup();
    gtk_main_quit();
}

static GtkWidget *label(const char *t) { GtkWidget *l = gtk_label_new(t); gtk_label_set_xalign(l, 0); return l; }
static GtkWidget *text_area(GtkWidget *box, int min_h) {
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL), *tv = gtk_text_view_new();
    gtk_text_view_set_editable(tv, 0); gtk_text_view_set_monospace(tv, 1); gtk_text_view_set_wrap_mode(tv, 3);
    gtk_scrolled_window_set_shadow_type(sw, 1);
    if (min_h > 0) gtk_widget_set_size_request(sw, -1, min_h);
    gtk_container_add(sw, tv);
    gtk_box_pack_start(box, sw, min_h > 0 ? 0 : 1, min_h > 0 ? 0 : 1, 0);
    return tv;
}
static GtkWidget *button(GtkWidget *box, const char *t, void *fn) {
    GtkWidget *b = gtk_button_new_with_label(t);
    CONNECT(b, "clicked", fn, NULL);
    gtk_box_pack_start(box, b, 0, 0, 0);
    return b;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--telecharger-ffmpeg")) return ffdl_main(argv[2]);
    g_set_prgname("fusion-srt");
    gtk_init(&argc, &argv);
    char *exe = g_file_read_link("/proc/self/exe", NULL);
    appdir = exe ? g_path_get_dirname(exe) : g_strdup(".");
    ffmpeg = g_build_filename(appdir, "lib", "ffmpeg", NULL);
    if (g_file_test(ffmpeg, 4)) {
        ffmpeg = g_build_filename(appdir, "lib", "ffmpeg", "ffmpeg", NULL);
        if (!g_file_test(ffmpeg, 1)) ffmpeg = g_build_filename(appdir, "lib", "ffmpeg", "bin", "ffmpeg", NULL);
    }

    // Installe l'icône utilisateur et le .desktop si absent pour l'affichage immédiat sous Wayland/X11
    char *ic = install_user_icon();
    char *ud = user_shortcut_path();
    if (!g_file_test(ud, 1)) create_user_shortcut_silently(0);
    g_free(ud);

    gtk_window_set_default_icon_from_file(ic, NULL);
    gtk_window_set_default_icon_name("fusion-srt");

    win = gtk_window_new(0);
    gtk_window_set_title(win, "Fusion SRT");
    gtk_window_set_default_size(win, 820, 620);
    gtk_container_set_border_width(win, 10);
    CONNECT(win, "destroy", on_destroy, NULL);
    gtk_window_set_icon_from_file(win, ic, NULL);
    gtk_window_set_icon_name(win, "fusion-srt");
    g_free(ic);

    notebook = gtk_notebook_new();
    gtk_container_add(win, notebook);

    /* ---------- Onglet Fusion ---------- */
    GtkWidget *fusion_box = gtk_box_new(1, 8);
    gtk_container_set_border_width(fusion_box, 10);
    GtkWidget *fgrid = gtk_grid_new();
    gtk_grid_set_row_spacing(fgrid, 5); gtk_grid_set_column_spacing(fgrid, 8);
    gtk_box_pack_start(fusion_box, fgrid, 0, 0, 0);

    subs_l = label(""); gtk_label_set_line_wrap(subs_l, 1); gtk_label_set_line_wrap_mode(subs_l, 2); gtk_label_set_max_width_chars(subs_l, 60);
    video_e = gtk_entry_new(); subs_e = gtk_entry_new();
    gtk_entry_set_text(subs_e, "code.txt");
    gtk_widget_set_hexpand(video_e, 1); gtk_widget_set_hexpand(subs_e, 1);
    GtkWidget *bv = gtk_button_new_with_label("Parcourir…");
    subs_b = gtk_button_new_with_label("Parcourir…");
    CONNECT(bv, "clicked", on_browse, (gpointer)1); CONNECT(subs_b, "clicked", on_browse, NULL);
    gtk_grid_attach(fgrid, label("Vidéo"), 0, 0, 1, 1); gtk_grid_attach(fgrid, video_e, 1, 0, 1, 1); gtk_grid_attach(fgrid, bv, 2, 0, 1, 1);
    gtk_grid_attach(fgrid, label("Sous-titres"), 0, 1, 1, 1); gtk_grid_attach(fgrid, subs_e, 1, 1, 1, 1); gtk_grid_attach(fgrid, subs_b, 2, 1, 1, 1);
    gtk_grid_attach(fgrid, subs_l, 1, 2, 2, 1);

    GtkWidget *buttons = gtk_box_new(0, 8);
    gtk_box_pack_start(fusion_box, buttons, 0, 0, 0);
    go_b = button(buttons, "Fusionner", on_go);
    stop_b = button(buttons, "Arrêter", on_stop);
    open_b = button(buttons, "Ouvrir", on_open);
    button(buttons, "Aide", on_help);
    subs_cb = gtk_check_button_new_with_label("Sous-titres");
    gtk_toggle_button_set_active(subs_cb, 1);
    CONNECT(subs_cb, "toggled", on_subs_toggle, NULL);
    gtk_box_pack_start(buttons, subs_cb, 0, 0, 0);
    gtk_widget_set_sensitive(stop_b, 0);
    gtk_widget_set_sensitive(open_b, 0);

    bar = gtk_progress_bar_new();
    gtk_box_pack_start(fusion_box, bar, 0, 0, 0);

    prog_l = label("En attente…");
    gtk_label_set_ellipsize(prog_l, 3 /* PANGO_ELLIPSIZE_END */);
    gtk_box_pack_start(fusion_box, prog_l, 0, 0, 0);

    gtk_box_pack_start(fusion_box, label("Console :"), 0, 0, 0);
    log_v = text_area(fusion_box, 0);
    log_line(g_file_test(ffmpeg, 1) ? "Prêt." : "ffmpeg absent dans ./lib : il sera téléchargé automatiquement au premier « Fusionner ».");

    gtk_notebook_append_page(notebook, fusion_box, gtk_label_new("Fusion"));

    /* ---------- Onglet Paramètres (grille compacte 2 colonnes pour tout faire tenir) ---------- */
    GtkWidget *params_box = gtk_box_new(1, 6);
    gtk_container_set_border_width(params_box, 10);
    GtkWidget *pgrid = gtk_grid_new();
    gtk_grid_set_row_spacing(pgrid, 4); gtk_grid_set_column_spacing(pgrid, 8);
    gtk_box_pack_start(params_box, pgrid, 0, 0, 0);

    void *k = g_key_file_new();
    char *conf = g_build_filename(appdir, "reglages.ini", NULL);
    g_key_file_load_from_file(k, conf, 0, NULL);
    for (int i = 0; i < NF; i++) {
        char *v = g_key_file_get_string(k, "options", F[i].key, NULL);
        opt_e[i] = gtk_entry_new();
        gtk_widget_set_hexpand(opt_e[i], 1);
        gtk_entry_set_text(opt_e[i], v ? v : F[i].def);
        g_free(v);
    }
    g_key_file_free(k); g_free(conf);

    /* Lignes pleine largeur (0..2) : Options générales, Style des sous-titres, Fichier de sortie */
    gtk_grid_attach(pgrid, label(F[0].label), 0, 0, 1, 1);
    gtk_grid_attach(pgrid, opt_e[0], 1, 0, 3, 1);
    gtk_grid_attach(pgrid, label(F[1].label), 0, 1, 1, 1);
    gtk_grid_attach(pgrid, opt_e[1], 1, 1, 3, 1);
    gtk_grid_attach(pgrid, label(F[10].label), 0, 2, 1, 1);
    gtk_grid_attach(pgrid, opt_e[10], 1, 2, 3, 1);

    /* Lignes en 2 colonnes pour les 8 autres paramètres */
    const int paired[8] = {2, 3, 4, 5, 6, 7, 8, 9};
    for (int idx_p = 0; idx_p < 8; idx_p++) {
        int idx = paired[idx_p];
        int row = 3 + (idx_p / 2);
        int col = (idx_p % 2) * 2;
        gtk_grid_attach(pgrid, label(F[idx].label), col, row, 1, 1);
        gtk_grid_attach(pgrid, opt_e[idx], col + 1, row, 1, 1);
    }

    GtkWidget *cmdbox = gtk_box_new(1, 0);
    cmd_v = text_area(cmdbox, 65);
    gtk_box_pack_start(params_box, label("Commande ffmpeg :"), 0, 0, 0);
    gtk_box_pack_start(params_box, cmdbox, 1, 1, 0);

    GtkWidget *pbottom = gtk_box_new(0, 8);
    gtk_box_pack_start(params_box, pbottom, 0, 0, 0);
    button(pbottom, "Valeurs d'origine", on_reset);
    install_b = button(pbottom, "Install ffmpeg", on_install);
    short_b = button(pbottom, "Créer raccourci", on_shortcut);

    gtk_notebook_append_page(notebook, params_box, gtk_label_new("Paramètres"));

    /* Signaux */
    CONNECT(video_e, "changed", on_changed, NULL);
    CONNECT(subs_e, "changed", on_changed, NULL);
    for (int i = 0; i < NF; i++) CONNECT(opt_e[i], "changed", on_changed, NULL);

    if (argc > 1) gtk_entry_set_text(video_e, argv[1]);
    refresh();
    gtk_widget_show_all(win);
    gtk_main();
    return 0;
}
