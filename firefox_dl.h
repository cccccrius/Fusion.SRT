/* Téléchargement de ffmpeg par ouverture directe de l'URL dans le Firefox de l'utilisateur.
 * Aucune récupération ni copie de profil/proxy Firefox : Firefox utilise directement sa session
 * et sa configuration réseau habituelles. On surveille le dossier de téléchargements de l'utilisateur
 * jusqu'à ce que l'archive soit complètement écrite (absence de .part, taille stable), puis on extrait
 * le binaire ffmpeg dans ./lib (destination).
 * Lancé dans un processus à part : <application> --telecharger-ffmpeg <destination> */
#pragma once
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef FFDL_URL
#define FFDL_URL "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-linux64-gpl.tar.xz"
#endif
#define FFDL_PREFIX "ffmpeg-master-latest-linux64-gpl"

static volatile sig_atomic_t ffdl_stop = 0;

static void ffdl_signal(int s) {
    (void)s;
    ffdl_stop = 1;
}

/* lance une commande (sans shell) ; sortie facultative redirigée ; renvoie 0 si succès */
static int ffdl_run(const char *const argv[], const char *dossier, const char *sortie) {
    pid_t p = fork();
    if (p == 0) {
        if (dossier && chdir(dossier)) _exit(126);
        if (sortie) {
            int fd = open(sortie, O_WRONLY | O_CREAT | O_TRUNC, 0755);
            if (fd < 0 || dup2(fd, 1) < 0) _exit(126);
            close(fd);
        }
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    int st = 1;
    if (p < 0 || waitpid(p, &st, 0) != p) return 1;
    return !(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

/* Détermine le dossier Téléchargements de l'utilisateur (XDG_DOWNLOAD_DIR, user-dirs.dirs, ~/Téléchargements, ~/Downloads) */
static void ffdl_trouver_dossier_telechargements(char *out, size_t taille) {
    const char *env = getenv("XDG_DOWNLOAD_DIR");
    if (env && env[0] == '/') {
        snprintf(out, taille, "%s", env);
        return;
    }
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";

    char cfg[1024];
    snprintf(cfg, sizeof cfg, "%s/.config/user-dirs.dirs", home);
    FILE *f = fopen(cfg, "r");
    if (f) {
        char ligne[1024];
        while (fgets(ligne, sizeof ligne, f)) {
            char *p = ligne;
            while (*p == ' ' || *p == '\t') p++;
            if (strncmp(p, "XDG_DOWNLOAD_DIR=", 17) != 0) continue;
            p += 17;
            if (*p == '"') p++;
            char *fin = strchr(p, '"');
            if (fin) *fin = 0;
            if (strncmp(p, "$HOME/", 6) == 0) {
                snprintf(out, taille, "%s/%s", home, p + 6);
                fclose(f);
                return;
            } else if (p[0] == '/') {
                snprintf(out, taille, "%s", p);
                fclose(f);
                return;
            }
        }
        fclose(f);
    }

    char cand[1024];
    struct stat st;
    snprintf(cand, sizeof cand, "%s/Téléchargements", home);
    if (stat(cand, &st) == 0 && S_ISDIR(st.st_mode)) {
        snprintf(out, taille, "%s", cand);
        return;
    }
    snprintf(cand, sizeof cand, "%s/Downloads", home);
    if (stat(cand, &st) == 0 && S_ISDIR(st.st_mode)) {
        snprintf(out, taille, "%s", cand);
        return;
    }
    snprintf(out, taille, "%s", home);
}

/* Cherche dans dl_dir un fichier correspondant à ffmpeg-master-latest-linux64-gpl*.tar.xz (y compris (1).tar.xz) */
static int ffdl_chercher_archive(const char *dl_dir, time_t depuis, char *archive_out, size_t archive_sz,
                                 long long *taille_out, int *en_cours_out) {
    DIR *d = opendir(dl_dir);
    if (!d) return 0;

    int trouve = 0;
    time_t meilleur_mtime = 0;
    *en_cours_out = 0;
    *taille_out = 0;

    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *nom = e->d_name;
        if (strncmp(nom, FFDL_PREFIX, strlen(FFDL_PREFIX)) != 0) continue;

        char chemin[2048];
        snprintf(chemin, sizeof chemin, "%s/%s", dl_dir, nom);
        struct stat st;
        if (stat(chemin, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (st.st_mtime < depuis - 5) continue;

        size_t len = strlen(nom);
        int is_part = (len > 5 && strcmp(nom + len - 5, ".part") == 0);
        int is_tar_xz = (len > 7 && strcmp(nom + len - 7, ".tar.xz") == 0);
        if (!is_part && !is_tar_xz) continue;

        if (is_part) {
            *en_cours_out = 1;
            if ((long long)st.st_size > *taille_out) *taille_out = (long long)st.st_size;
        } else if (is_tar_xz) {
            /* Vérifie qu'il n'existe pas un fichier .part associé en cours d'écriture */
            char part_chemin[2100];
            struct stat st_part;
            snprintf(part_chemin, sizeof part_chemin, "%s.part", chemin);
            if (stat(part_chemin, &st_part) == 0) {
                *en_cours_out = 1;
                if ((long long)st_part.st_size > *taille_out) *taille_out = (long long)st_part.st_size;
                continue;
            }
            if (!trouve || st.st_mtime >= meilleur_mtime) {
                meilleur_mtime = st.st_mtime;
                snprintf(archive_out, archive_sz, "%s", chemin);
                *taille_out = (long long)st.st_size;
                trouve = 1;
            }
        }
    }
    closedir(d);
    return trouve;
}

static int ffdl_ouvrir_dans_firefox(const char *url) {
    pid_t p = fork();
    if (p == 0) {
        int nul = open("/dev/null", O_WRONLY);
        if (nul >= 0) {
            dup2(nul, STDOUT_FILENO);
            dup2(nul, STDERR_FILENO);
            close(nul);
        }
        execlp("firefox", "firefox", url, (char *)NULL);
        execlp("xdg-open", "xdg-open", url, (char *)NULL);
        _exit(127);
    }
    if (p < 0) return 0;
    /* firefox délègue généralement immédiatement à l'instance ouverte ou lance le navigateur */
    int st = 0;
    for (int i = 0; i < 20; i++) {
        pid_t r = waitpid(p, &st, WNOHANG);
        if (r == p) return WIFEXITED(st) && WEXITSTATUS(st) == 0;
        usleep(100000);
    }
    return 1;
}

static int ffdl_main(const char *destination) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGTERM, ffdl_signal);
    signal(SIGINT, ffdl_signal);
    signal(SIGHUP, ffdl_signal);

    char dl_dir[1024];
    ffdl_trouver_dossier_telechargements(dl_dir, sizeof dl_dir);

    time_t debut = time(NULL);
    printf("[1/3] Ouverture de l'URL dans Firefox…\n");
    printf("URL : %s\n", FFDL_URL);
    if (!ffdl_ouvrir_dans_firefox(FFDL_URL)) {
        printf("[ERREUR] Impossible de lancer Firefox.\n");
        return 1;
    }

    printf("[2/3] Surveillance du téléchargement dans %s…\n", dl_dir);
    char archive[2048] = "";
    long long derniere_taille = -1;
    long long taille_validee = -1;
    int ticks_stables = 0;
    int inactivite = 0;

    while (!ffdl_stop) {
        sleep(1);
        char cand[2048] = "";
        long long taille = 0;
        int en_cours = 0;
        int fini_trouve = ffdl_chercher_archive(dl_dir, debut, cand, sizeof cand, &taille, &en_cours);

        if (taille > 0 && taille != derniere_taille) {
            printf("Téléchargement : %lld Mo\n", taille >> 20);
            derniere_taille = taille;
            inactivite = 0;
        } else {
            inactivite++;
        }

        if (fini_trouve && !en_cours && taille > 10 * 1024 * 1024) {
            if (taille == taille_validee) {
                ticks_stables++;
            } else {
                taille_validee = taille;
                ticks_stables = 1;
            }
            /* Fichier complet, sans .part et taille stable pendant 2 secondes */
            if (ticks_stables >= 2) {
                snprintf(archive, sizeof archive, "%s", cand);
                break;
            }
        } else {
            taille_validee = -1;
            ticks_stables = 0;
        }

        /* Abandon après 10 minutes sans activité */
        if (inactivite > 600) {
            printf("[ERREUR] Délai dépassé : aucun téléchargement terminé dans %s.\n", dl_dir);
            return 1;
        }
    }

    if (ffdl_stop || !archive[0]) {
        printf("[ERREUR] Téléchargement annulé.\n");
        return 1;
    }

    printf("[3/3] Fichier terminé (%s). Extraction de ffmpeg dans ./lib…\n", archive);
    char dossier[2048], tmp[2100];
    snprintf(dossier, sizeof dossier, "%s", destination);
    char *slash = strrchr(dossier, '/');
    if (slash) *slash = 0;
    const char *mk[] = {"mkdir", "-p", dossier, NULL};
    ffdl_run(mk, NULL, NULL);

    snprintf(tmp, sizeof tmp, "%s.partiel", destination);
    const char *tar[] = {"tar", "-xJOf", archive, "--wildcards", "*/bin/ffmpeg", NULL};
    if (!ffdl_run(tar, NULL, tmp) && chmod(tmp, 0755) == 0 && rename(tmp, destination) == 0) {
        printf("[OK] FFmpeg installé dans %s\n", destination);
        return 0;
    }

    unlink(tmp);
    printf("[ERREUR] Extraction impossible depuis %s.\n", archive);
    return 1;
}
