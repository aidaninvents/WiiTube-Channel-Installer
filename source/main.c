/*
 * Wii Tube Channel Installer v1.0.1
 * Installs or uninstalls the Wii Tube Forwarder channel (WTUB) safely on Wii.
 *
 * - Refuses to write a Wii channel WAD on Wii U vWii (brick protection).
 * - Only accepts WADs whose Title ID matches WTUB (0x0001000157545542).
 * - Contains NO Wii Common Key; IOS performs all content decryption natively.
 */

#include <gccore.h>
#include <ogcsys.h>
#include <wiiuse/wpad.h>
#include <fat.h>
#include <sdcard/wiisd_io.h>
#include <ogc/usbstorage.h>

#include <malloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WTUB_TITLE_ID   0x0001000157545542ULL
#define WAD_ALIGN(x)    (((x) + 63U) & ~63U)
#define CHUNK_SIZE      (64U * 1024U)

static void *xfb = NULL;
static GXRModeObj *rmode = NULL;

static const char *WAD_CANDIDATES[] = {
    "sd:/wad/WiiTube_Forwarder_WTUB.wad",
    "usb:/wad/WiiTube_Forwarder_WTUB.wad",
    "usb1:/wad/WiiTube_Forwarder_WTUB.wad",
};

static const char *APP_CANDIDATES[] = {
    "sd:/apps/wiitube/boot.dol",
    "usb:/apps/wiitube/boot.dol",
    "usb1:/apps/wiitube/boot.dol",
};

static inline uint16_t be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline uint64_t be64(const uint8_t *p) {
    return ((uint64_t)be32(p) << 32) | be32(p + 4);
}

static void init_video(void) {
    VIDEO_Init();
    WPAD_Init();
    PAD_Init();

    rmode = VIDEO_GetPreferredMode(NULL);
    xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    console_init(xfb, 20, 20, rmode->fbWidth - 40, rmode->xfbHeight - 40,
                 rmode->fbWidth * VI_DISPLAY_PIX_SZ);

    VIDEO_Configure(rmode);
    VIDEO_SetNextFramebuffer(xfb);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE)
        VIDEO_WaitVSync();
}

static bool is_vwii(void) {
    /* On Wii U vWii, IOS512 (00000001-00000200) is always present. */
    int fd = IOS_Open("/title/00000001/00000200/content/title.tmd", 1);
    if (fd >= 0) {
        IOS_Close(fd);
        return true;
    }
    return false;
}

static bool has_ahbprot(void) {
    return (*(volatile uint32_t *)0xCD800064U == 0xFFFFFFFFU);
}

static bool file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static const char *find_first_existing(const char **list, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (file_exists(list[i])) return list[i];
    }
    return NULL;
}

static bool sd_mounted = false;
static bool usb_mounted = false;

static void mount_storage(void) {
    fatUnmount("sd");
    fatUnmount("usb");
    fatInitDefault();

    sd_mounted = fatMountSimple("sd", &__io_wiisd);
    if (!sd_mounted) {
        sd_mounted = file_exists("sd:/apps/wiitube/boot.dol") ||
                     file_exists("sd:/wad/WiiTube_Forwarder_WTUB.wad");
    }

    usb_mounted = fatMountSimple("usb", &__io_usbstorage);
    if (!usb_mounted) {
        /* Some USB flash drives need a moment to wake under IOS58. */
        usleep(250000);
        usb_mounted = fatMountSimple("usb", &__io_usbstorage);
    }
}

static bool is_wtub_installed(void) {
    uint32_t count = 0;
    s32 ret = ES_GetTitleContentsCount(WTUB_TITLE_ID, &count);
    return (ret >= 0 && count > 0);
}

static void read_buttons(uint32_t *pressed) {
    WPAD_ScanPads();
    PAD_ScanPads();
    uint32_t w = WPAD_ButtonsDown(0);
    uint32_t g = PAD_ButtonsDown(0);
    uint32_t out = 0;

    if ((w & WPAD_BUTTON_UP)   || (g & PAD_BUTTON_UP))    out |= 1U;
    if ((w & WPAD_BUTTON_DOWN) || (g & PAD_BUTTON_DOWN))  out |= 2U;
    if ((w & WPAD_BUTTON_A)    || (g & PAD_BUTTON_A))     out |= 4U;
    if ((w & WPAD_BUTTON_B)    || (g & PAD_BUTTON_B))     out |= 8U;
    if ((w & WPAD_BUTTON_HOME) || (g & PAD_BUTTON_START)) out |= 16U;
    if ((w & WPAD_BUTTON_1)    || (g & PAD_BUTTON_X))     out |= 32U;

    *pressed = out;
}

static bool confirm_prompt(const char *title, const char *line1, const char *line2) {
    printf("\x1b[2J\x1b[H");
    printf("\x1b[41;37m  Wii Tube Channel Installer v1.0.1  \x1b[40;37m\n\n");
    printf("\x1b[33m%s\x1b[37m\n\n", title);
    printf("%s\n", line1);
    if (line2) printf("%s\n", line2);
    printf("\n\x1b[32m[A]\x1b[37m Confirm    \x1b[31m[B]\x1b[37m Cancel\n");

    for (;;) {
        uint32_t btn = 0;
        read_buttons(&btn);
        if (btn & 4U) return true;
        if (btn & (8U | 16U)) return false;
        VIDEO_WaitVSync();
    }
}

static void wait_key(const char *msg) {
    printf("\n%s\n", msg ? msg : "Press [A] or [B] to continue...");
    for (;;) {
        uint32_t btn = 0;
        read_buttons(&btn);
        if (btn & (4U | 8U | 16U)) break;
        VIDEO_WaitVSync();
    }
}

static void *read_blob(FILE *fp, uint32_t size, uint32_t *padded_out) {
    uint32_t padded = WAD_ALIGN(size);
    void *buf = memalign(32, padded);
    if (!buf) return NULL;
    memset(buf, 0, padded);
    if (size > 0 && fread(buf, 1, size, fp) != size) {
        free(buf);
        return NULL;
    }
    uint32_t skip = padded - size;
    if (skip > 0 && fseek(fp, (long)skip, SEEK_CUR) != 0) {
        free(buf);
        return NULL;
    }
    if (padded_out) *padded_out = padded;
    return buf;
}

static void install_wad(const char *wad_path) {
    printf("\x1b[2J\x1b[H");
    printf("\x1b[41;37m  Installing Wii Tube Channel (WTUB)  \x1b[40;37m\n\n");
    printf("Source: %s\n", wad_path);

    FILE *fp = fopen(wad_path, "rb");
    if (!fp) {
        printf("\x1b[31mError:\x1b[37m Could not open WAD file.\n");
        wait_key(NULL);
        return;
    }

    uint8_t hdr[32];
    if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        printf("\x1b[31mError:\x1b[37m Invalid or truncated WAD header.\n");
        fclose(fp);
        wait_key(NULL);
        return;
    }

    uint32_t hdr_len   = be32(hdr + 0x00);
    uint32_t certs_len = be32(hdr + 0x08);
    uint32_t crl_len   = be32(hdr + 0x0C);
    uint32_t tik_len   = be32(hdr + 0x10);
    uint32_t tmd_len   = be32(hdr + 0x14);
    uint32_t data_len  = be32(hdr + 0x18);

    if (hdr_len != 0x20 || certs_len == 0 || tik_len < 0x2A4 || tmd_len < 0x1E4 || data_len == 0) {
        printf("\x1b[31mError:\x1b[37m WAD header fields look invalid.\n");
        fclose(fp);
        wait_key(NULL);
        return;
    }

    if (fseek(fp, (long)WAD_ALIGN(hdr_len), SEEK_SET) != 0) {
        printf("\x1b[31mError:\x1b[37m Seek failed.\n");
        fclose(fp);
        wait_key(NULL);
        return;
    }

    uint32_t certs_pad = 0, crl_pad = 0, tik_pad = 0, tmd_pad = 0;
    uint8_t *certs = (uint8_t *)read_blob(fp, certs_len, &certs_pad);
    uint8_t *crl   = crl_len ? (uint8_t *)read_blob(fp, crl_len, &crl_pad) : NULL;
    uint8_t *tik   = (uint8_t *)read_blob(fp, tik_len, &tik_pad);
    uint8_t *tmd   = (uint8_t *)read_blob(fp, tmd_len, &tmd_pad);
    uint8_t *chunk = (uint8_t *)memalign(32, CHUNK_SIZE);

    if (!certs || (crl_len && !crl) || !tik || !tmd || !chunk) {
        printf("\x1b[31mError:\x1b[37m Out of memory reading WAD.\n");
        free(certs); free(crl); free(tik); free(tmd); free(chunk);
        fclose(fp);
        wait_key(NULL);
        return;
    }

    uint64_t tid = be64(tmd + 0x18C);
    uint16_t num_contents = be16(tmd + 0x1DE);
    if (tid != WTUB_TITLE_ID) {
        printf("\x1b[31mRefused:\x1b[37m WAD Title ID is 0x%016llX, expected WTUB (0x%016llX).\n",
               (unsigned long long)tid, (unsigned long long)WTUB_TITLE_ID);
        free(certs); free(crl); free(tik); free(tmd); free(chunk);
        fclose(fp);
        wait_key(NULL);
        return;
    }

    if (tmd_len < (uint32_t)(0x1E4 + num_contents * 36U)) {
        printf("\x1b[31mError:\x1b[37m TMD truncated for %u contents.\n", num_contents);
        free(certs); free(crl); free(tik); free(tmd); free(chunk);
        fclose(fp);
        wait_key(NULL);
        return;
    }

    printf("Title ID: 0x%016llX (WTUB), Contents: %u\n\n", (unsigned long long)tid, num_contents);

    printf("Adding ticket...\n");
    s32 ret = ES_AddTicket((signed_blob *)tik, tik_len,
                           (signed_blob *)certs, certs_len,
                           crl ? (signed_blob *)crl : NULL, crl_len);
    if (ret < 0) {
        printf("\x1b[31mES_AddTicket failed:\x1b[37m %d\n", ret);
        if (ret == -2011 || ret == -1022) {
            printf("Tip: Your active IOS may block custom-signed WADs.\n");
            printf("     Install with YAWM ModMii Edition if needed.\n");
        }
        free(certs); free(crl); free(tik); free(tmd); free(chunk);
        fclose(fp);
        wait_key(NULL);
        return;
    }

    printf("Starting title install...\n");
    ret = ES_AddTitleStart((signed_blob *)tmd, tmd_len,
                           (signed_blob *)certs, certs_len,
                           crl ? (signed_blob *)crl : NULL, crl_len);
    if (ret < 0) {
        printf("\x1b[31mES_AddTitleStart failed:\x1b[37m %d\n", ret);
        free(certs); free(crl); free(tik); free(tmd); free(chunk);
        fclose(fp);
        wait_key(NULL);
        return;
    }

    for (uint16_t i = 0; i < num_contents; i++) {
        const uint8_t *cr = tmd + 0x1E4 + (size_t)i * 36U;
        uint32_t cid  = be32(cr + 0x00);
        uint16_t idx  = be16(cr + 0x04);
        uint64_t size = be64(cr + 0x08);
        uint32_t padded = WAD_ALIGN((uint32_t)size);

        printf("  Content %u/%u (id=%08X, idx=%u, %u bytes)...\n",
               (unsigned)(i + 1), (unsigned)num_contents, cid, idx, (unsigned)size);

        s32 cfd = ES_AddContentStart(tid, cid);
        if (cfd < 0) {
            printf("\x1b[31mES_AddContentStart failed:\x1b[37m %d\n", cfd);
            ES_AddTitleCancel();
            ret = cfd;
            break;
        }

        uint32_t remaining = padded;
        while (remaining > 0) {
            uint32_t to_read = (remaining > CHUNK_SIZE) ? CHUNK_SIZE : remaining;
            if (fread(chunk, 1, to_read, fp) != to_read) {
                printf("\x1b[31mError:\x1b[37m Unexpected EOF reading content %08X.\n", cid);
                ret = -1;
                break;
            }
            ret = ES_AddContentData(cfd, chunk, to_read);
            if (ret < 0) {
                printf("\x1b[31mES_AddContentData failed:\x1b[37m %d\n", ret);
                break;
            }
            remaining -= to_read;
        }

        if (ret < 0) {
            ES_AddContentFinish(cfd);
            ES_AddTitleCancel();
            break;
        }

        ret = ES_AddContentFinish(cfd);
        if (ret < 0) {
            printf("\x1b[31mES_AddContentFinish failed:\x1b[37m %d\n", ret);
            ES_AddTitleCancel();
            break;
        }
    }

    if (ret >= 0) {
        ret = ES_AddTitleFinish();
        if (ret < 0) {
            printf("\x1b[31mES_AddTitleFinish failed:\x1b[37m %d\n", ret);
            ES_AddTitleCancel();
        } else {
            printf("\n\x1b[32mSuccess!\x1b[37m Wii Tube Channel (WTUB) is installed!\n");
        }
    }

    free(certs); free(crl); free(tik); free(tmd); free(chunk);
    fclose(fp);
    wait_key(NULL);
}

static void uninstall_wtub(void) {
    printf("\x1b[2J\x1b[H");
    printf("\x1b[41;37m  Uninstalling Wii Tube Channel (WTUB)  \x1b[40;37m\n\n");

    s32 r1 = ES_DeleteTitleContent(WTUB_TITLE_ID);
    s32 r2 = ES_DeleteTitle(WTUB_TITLE_ID);
    if (r1 >= 0 && r2 >= 0) {
        printf("\x1b[32mSuccess!\x1b[37m Wii Tube Channel (WTUB) has been removed.\n");
    } else {
        printf("\x1b[31mUninstall error:\x1b[37m content=%d, title=%d\n", r1, r2);
    }
    wait_key(NULL);
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    init_video();
    mount_storage();

    const bool vwii = is_vwii();
    const bool ahb  = has_ahbprot();
    int cursor = 0;

    const char *items[3] = {
        "Install Wii Tube Channel (WTUB)",
        "Uninstall Wii Tube Channel (WTUB)",
        "Exit to Homebrew Channel",
    };

    for (;;) {
        const char *wad_path = find_first_existing(WAD_CANDIDATES, 3);
        const char *app_path = find_first_existing(APP_CANDIDATES, 3);
        const bool installed = is_wtub_installed();

        printf("\x1b[2J\x1b[H");
        printf("\x1b[41;37m  Wii Tube Channel Installer v1.0.1  \x1b[40;37m\n\n");

        printf("Console:   %s\n", vwii ? "\x1b[31mWii U (vWii) - BLOCKED\x1b[37m" : "\x1b[32mOriginal Wii\x1b[37m");
        printf("AHBPROT:   %s\n", ahb  ? "\x1b[32mEnabled\x1b[37m" : "\x1b[33mDisabled\x1b[37m");
        printf("Storage:   SD %s  |  USB %s\n",
               sd_mounted  ? "\x1b[32mReady\x1b[37m" : "\x1b[33m--\x1b[37m",
               usb_mounted ? "\x1b[32mReady\x1b[37m" : "\x1b[33m--\x1b[37m");
        printf("Wii Tube:  %s\n", app_path ? app_path : "\x1b[33mNot found (sd:/ or usb:/apps/wiitube/boot.dol)\x1b[37m");
        printf("WTUB WAD:  %s\n", wad_path ? wad_path : "\x1b[33mNot found (sd:/ or usb:/wad/WiiTube_Forwarder_WTUB.wad)\x1b[37m");
        printf("Channel:   %s\n\n", installed ? "\x1b[32mInstalled\x1b[37m" : "\x1b[37mNot installed\x1b[37m");

        printf("Safety: Always have BootMii + Priiloader installed first.\n\n");

        for (int i = 0; i < 3; i++) {
            if (i == cursor) {
                printf("  \x1b[36m>\x1b[37m \x1b[47;30m %s \x1b[40;37m\n", items[i]);
            } else {
                printf("    %s\n", items[i]);
            }
        }

        printf("\nD-Pad: Move  [A]: Select  [1/X]: Refresh SD/USB  [HOME]: Exit\n");

        uint32_t btn = 0;
        while (btn == 0) {
            read_buttons(&btn);
            VIDEO_WaitVSync();
        }

        if (btn & 32U) {
            mount_storage();
            continue;
        }
        if (btn & 1U) cursor = (cursor + 2) % 3;
        if (btn & 2U) cursor = (cursor + 1) % 3;
        if (btn & 16U) break;

        if (btn & 4U) {
            if (cursor == 0) {
                if (vwii) {
                    printf("\x1b[2J\x1b[H");
                    printf("\x1b[31mBlocked for safety!\x1b[37m\n");
                    printf("This installer is for original Wii only.\n");
                    printf("Installing a Wii channel WAD on Wii U vWii can brick vWii.\n");
                    wait_key(NULL);
                } else if (!wad_path) {
                    printf("\x1b[2J\x1b[H");
                    printf("\x1b[33mWAD file not found.\x1b[37m\n\n");
                    printf("Place your verified WiiTube_Forwarder_WTUB.wad at:\n");
                    printf("  sd:/wad/WiiTube_Forwarder_WTUB.wad\n");
                    printf("  (or usb:/wad/WiiTube_Forwarder_WTUB.wad)\n\n");
                    printf("Pack it using forwarder.dol from Wii Tube Channel Installer 1.0.0.\n");
                    wait_key(NULL);
                } else if (confirm_prompt(
                    "Confirm Channel Install",
                    "Install Wii Tube Forwarder (WTUB) to Wii NAND?",
                    wad_path)) {
                    install_wad(wad_path);
                }
            } else if (cursor == 1) {
                if (vwii) {
                    printf("\x1b[2J\x1b[H");
                    printf("\x1b[31mBlocked for safety on vWii.\x1b[37m\n");
                    wait_key(NULL);
                } else if (!installed) {
                    printf("\x1b[2J\x1b[H");
                    printf("Wii Tube Channel (WTUB) is not currently installed.\n");
                    wait_key(NULL);
                } else if (confirm_prompt(
                    "Confirm Channel Uninstall",
                    "Remove Wii Tube Forwarder (WTUB) from Wii NAND?",
                    "Your Wii Tube app on SD/USB will NOT be deleted.")) {
                    uninstall_wtub();
                }
            } else if (cursor == 2) {
                break;
            }
        }
    }

    return 0;
}
