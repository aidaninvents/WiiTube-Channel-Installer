/*
 * Wii Tube Channel Installer v1.2.2
 * 1-click Homebrew Channel installer for the Wii Tube Forwarder channel (WTUB).
 *
 * - Embeds Wii Tube - WTUB.wad directly inside boot.dol (also supports an
 *   optional WTUB WAD at sd:/wad/Wii_Tube.wad or usb:/wad/Wii_Tube.wad).
 * - Uses in-memory AHBPROT runtime IOS patching (libruntimeiospatch) so
 *   custom-signed WTUB WADs install on stock IOS58 without flashing cIOS.
 * - Refuses to write a Wii channel WAD on Wii U vWii (brick protection).
 * - Verifies Title ID matches WTUB (0x0001000157545542) before touching NAND.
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

#include "runtimeiospatch.h"

extern const u8 wtub_wad[];
extern const u8 wtub_wad_end[];

#define WTUB_TITLE_ID   0x0001000157545542ULL
#define WAD_ALIGN(x)    (((x) + 63U) & ~63U)
#define CHUNK_SIZE      (64U * 1024U)

static void *xfb = NULL;
static GXRModeObj *rmode = NULL;

static const char *APP_CANDIDATES[] = {
    "sd:/apps/wiitube/boot.dol",
    "usb:/apps/wiitube/boot.dol",
    "usb1:/apps/wiitube/boot.dol",
};

static const char *WAD_CANDIDATES[] = {
    "sd:/wad/Wii_Tube.wad",
    "sd:/wad/Wii Tube - WTUB.wad",
    "sd:/wad/WiiTube_Forwarder_WTUB.wad",
    "usb:/wad/Wii_Tube.wad",
    "usb:/wad/Wii Tube - WTUB.wad",
    "usb:/wad/WiiTube_Forwarder_WTUB.wad",
};

static bool ios_patched = false;
static int ios_patch_count = 0;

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

static int apply_ios_patches(bool verbose) {
    if (ios_patched) return ios_patch_count;
    if (!has_ahbprot()) return ERROR_AHBPROT;

    s32 ret = IosPatch_RUNTIME(true, true, false, false, verbose);
    if (ret > 0) {
        ios_patched = true;
        ios_patch_count = (int)ret;
    }
    return (int)ret;
}

static uint8_t *load_external_wad(const char *path, size_t *size_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0x40 || sz > 32L * 1024L * 1024L) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)memalign(32, (size_t)sz);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) {
        free(buf);
        return NULL;
    }
    *size_out = (size_t)sz;
    return buf;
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
    if (!sd_mounted) sd_mounted = file_exists("sd:/apps/wiitube/boot.dol");

    usb_mounted = fatMountSimple("usb", &__io_usbstorage);
    if (!usb_mounted) {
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
    if ((w & WPAD_BUTTON_1)    || (g & PAD_BUTTON_X))      out |= 32U;

    *pressed = out;
}

static bool confirm_prompt(const char *title, const char *line1, const char *line2) {
    printf("\x1b[2J\x1b[H");
    printf("\x1b[41;37m  Wii Tube Channel Installer v1.2.2  \x1b[40;37m\n\n");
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

static void *copy_aligned_blob(const uint8_t *src, uint32_t size, uint32_t *padded_out) {
    uint32_t padded = WAD_ALIGN(size);
    void *buf = memalign(32, padded);
    if (!buf) return NULL;
    memset(buf, 0, padded);
    if (size > 0) memcpy(buf, src, size);
    if (padded_out) *padded_out = padded;
    return buf;
}

static bool install_wtub_wad(const char *ext_wad_path) {
    uint8_t *ext_wad = NULL;
    const uint8_t *wad = wtub_wad;
    size_t wad_size = (size_t)(wtub_wad_end - wtub_wad);

    printf("\x1b[2J\x1b[H");
    printf("\x1b[41;37m  Installing Wii Tube Channel (WTUB)  \x1b[40;37m\n\n");

    if (ext_wad_path) {
        size_t ext_size = 0;
        ext_wad = load_external_wad(ext_wad_path, &ext_size);
        if (ext_wad) {
            wad = ext_wad;
            wad_size = ext_size;
            printf("WAD Source: %s (%u bytes)\n", ext_wad_path, (unsigned)wad_size);
        } else {
            printf("\x1b[33mNote:\x1b[37m Failed to read %s, using embedded WAD.\n", ext_wad_path);
            printf("WAD Source: Embedded (%u bytes)\n", (unsigned)wad_size);
        }
    } else {
        printf("WAD Source: Embedded (%u bytes)\n", (unsigned)wad_size);
    }

    if (has_ahbprot() && !ios_patched) {
        printf("\nApplying runtime IOS patches (in memory only)...\n");
        int p = apply_ios_patches(true);
        if (p > 0) {
            printf("\x1b[32mPatched!\x1b[37m (%d patches applied to IOS%d)\n\n", p, IOS_GetVersion());
        } else {
            printf("\x1b[33mWarning:\x1b[37m Runtime patch returned %d (continuing anyway)\n\n", p);
        }
    } else if (!has_ahbprot()) {
        printf("\x1b[33mWarning:\x1b[37m AHBPROT is disabled! Stock IOS%d will likely block\n", IOS_GetVersion());
        printf("         custom-signed WADs. Launch from Homebrew Channel with\n");
        printf("         the included meta.xml (<ahb_access/>).\n\n");
    }

    if (wad_size < 0x40) {
        printf("\x1b[31mError:\x1b[37m Embedded WAD data is missing.\n");
        free(ext_wad);
        wait_key(NULL);
        return false;
    }

    uint32_t hdr_len   = be32(wad + 0x00);
    uint32_t certs_len = be32(wad + 0x08);
    uint32_t crl_len   = be32(wad + 0x0C);
    uint32_t tik_len   = be32(wad + 0x10);
    uint32_t tmd_len   = be32(wad + 0x14);
    uint32_t data_len  = be32(wad + 0x18);

    if (hdr_len != 0x20 || certs_len == 0 || tik_len < 0x2A4 || tmd_len < 0x1E4 || data_len == 0) {
        printf("\x1b[31mError:\x1b[37m WAD header fields look invalid.\n");
        free(ext_wad);
        wait_key(NULL);
        return false;
    }

    size_t off = WAD_ALIGN(hdr_len);
    const uint8_t *certs_src = wad + off; off += WAD_ALIGN(certs_len);
    const uint8_t *crl_src   = crl_len ? (wad + off) : NULL; off += WAD_ALIGN(crl_len);
    const uint8_t *tik_src   = wad + off; off += WAD_ALIGN(tik_len);
    const uint8_t *tmd_src   = wad + off; off += WAD_ALIGN(tmd_len);
    const uint8_t *data_src  = wad + off;

    if (off + data_len > wad_size) {
        printf("\x1b[31mError:\x1b[37m WAD appears truncated.\n");
        free(ext_wad);
        wait_key(NULL);
        return false;
    }

    uint32_t certs_pad = 0, crl_pad = 0, tik_pad = 0, tmd_pad = 0;
    uint8_t *certs = (uint8_t *)copy_aligned_blob(certs_src, certs_len, &certs_pad);
    uint8_t *crl   = crl_len ? (uint8_t *)copy_aligned_blob(crl_src, crl_len, &crl_pad) : NULL;
    uint8_t *tik   = (uint8_t *)copy_aligned_blob(tik_src, tik_len, &tik_pad);
    uint8_t *tmd   = (uint8_t *)copy_aligned_blob(tmd_src, tmd_len, &tmd_pad);
    uint8_t *chunk = (uint8_t *)memalign(32, CHUNK_SIZE);

    if (!certs || (crl_len && !crl) || !tik || !tmd || !chunk) {
        printf("\x1b[31mError:\x1b[37m Out of memory.\n");
        free(certs); free(crl); free(tik); free(tmd); free(chunk); free(ext_wad);
        wait_key(NULL);
        return false;
    }

    uint64_t tid = be64(tmd + 0x18C);
    uint16_t num_contents = be16(tmd + 0x1DE);
    if (tid != WTUB_TITLE_ID) {
        printf("\x1b[31mRefused:\x1b[37m WAD Title ID is 0x%016llX, expected WTUB (0x%016llX).\n",
               (unsigned long long)tid, (unsigned long long)WTUB_TITLE_ID);
        free(certs); free(crl); free(tik); free(tmd); free(chunk); free(ext_wad);
        wait_key(NULL);
        return false;
    }

    printf("Title ID: 0x%016llX (WTUB), Contents: %u\n\n", (unsigned long long)tid, num_contents);

    printf("Adding ticket...\n");
    s32 ret = ES_AddTicket((signed_blob *)tik, tik_len,
                           (signed_blob *)certs, certs_len,
                           crl ? (signed_blob *)crl : NULL, crl_len);
    if (ret < 0) {
        printf("\x1b[31mES_AddTicket failed:\x1b[37m %d\n", ret);
        if (ret == -2011 || ret == -1022) {
            printf("Tip: IOS%d rejected the ticket signature.\n", IOS_GetVersion());
            printf("     AHBPROT=%s, patches=%d.\n", has_ahbprot() ? "ON" : "OFF", ios_patch_count);
            printf("     Make sure HBC launches with meta.xml (<ahb_access/>).\n");
        }
        free(certs); free(crl); free(tik); free(tmd); free(chunk); free(ext_wad);
        wait_key(NULL);
        return false;
    }

    printf("Starting title install...\n");
    ret = ES_AddTitleStart((signed_blob *)tmd, tmd_len,
                           (signed_blob *)certs, certs_len,
                           crl ? (signed_blob *)crl : NULL, crl_len);
    if (ret < 0) {
        printf("\x1b[31mES_AddTitleStart failed:\x1b[37m %d\n", ret);
        free(certs); free(crl); free(tik); free(tmd); free(chunk); free(ext_wad);
        wait_key(NULL);
        return false;
    }

    size_t data_off = 0;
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
            uint32_t to_write = (remaining > CHUNK_SIZE) ? CHUNK_SIZE : remaining;
            if (data_off + to_write > data_len) {
                size_t avail = (data_off < data_len) ? (data_len - data_off) : 0;
                uint32_t pad_tail = padded - (uint32_t)size;
                if (to_write - avail <= pad_tail) {
                    memset(chunk, 0, to_write);
                    if (avail > 0) {
                        memcpy(chunk, data_src + data_off, avail);
                        data_off += avail;
                    }
                } else {
                    printf("\x1b[31mError:\x1b[37m Unexpected end of content data.\n");
                    ret = -1;
                    break;
                }
            } else {
                memcpy(chunk, data_src + data_off, to_write);
                data_off += to_write;
            }

            ret = ES_AddContentData(cfd, chunk, to_write);
            if (ret < 0) {
                printf("\x1b[31mES_AddContentData failed:\x1b[37m %d\n", ret);
                break;
            }
            remaining -= to_write;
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
            printf("\nPress \x1b[32m[A]\x1b[37m to reboot to Wii Menu, or \x1b[31m[B]\x1b[37m to stay here.\n");
            free(certs); free(crl); free(tik); free(tmd); free(chunk); free(ext_wad);
            for (;;) {
                uint32_t btn = 0;
                read_buttons(&btn);
                if (btn & 4U) {
                    SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
                }
                if (btn & (8U | 16U)) return true;
                VIDEO_WaitVSync();
            }
        }
    }

    free(certs); free(crl); free(tik); free(tmd); free(chunk); free(ext_wad);
    wait_key(NULL);
    return false;
}

static void uninstall_wtub(void) {
    printf("\x1b[2J\x1b[H");
    printf("\x1b[41;37m  Uninstalling Wii Tube Channel (WTUB)  \x1b[40;37m\n\n");

    if (has_ahbprot() && !ios_patched) {
        apply_ios_patches(false);
    }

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

    if (ahb && !vwii) {
        apply_ios_patches(false);
    }

    const char *items[3] = {
        "Install Wii Tube Channel (WTUB)",
        "Uninstall Wii Tube Channel (WTUB)",
        "Exit to Homebrew Channel",
    };

    for (;;) {
        const char *app_path = find_first_existing(APP_CANDIDATES, 3);
        const char *ext_wad_path = find_first_existing(WAD_CANDIDATES, 6);
        const bool installed = is_wtub_installed();
        const size_t wad_sz = (size_t)(wtub_wad_end - wtub_wad);

        printf("\x1b[2J\x1b[H");
        printf("\x1b[41;37m  Wii Tube Channel Installer v1.2.2  \x1b[40;37m\n\n");

        printf("Console:   %s  (IOS%d)\n",
               vwii ? "\x1b[31mWii U (vWii) - BLOCKED\x1b[37m" : "\x1b[32mOriginal Wii\x1b[37m",
               IOS_GetVersion());
        printf("AHBPROT:   %s  |  IOS Patch: %s\n",
               ahb ? "\x1b[32mEnabled\x1b[37m" : "\x1b[33mDisabled\x1b[37m",
               ios_patched ? "\x1b[32mActive\x1b[37m" : "\x1b[33mOff\x1b[37m");
        printf("Storage:   SD %s  |  USB %s\n",
               sd_mounted  ? "\x1b[32mReady\x1b[37m" : "\x1b[33m--\x1b[37m",
               usb_mounted ? "\x1b[32mReady\x1b[37m" : "\x1b[33m--\x1b[37m");
        printf("Wii Tube:  %s\n", app_path ? app_path : "\x1b[33mNot found (sd:/ or usb:/apps/wiitube/boot.dol)\x1b[37m");
        if (ext_wad_path) {
            printf("WTUB WAD:  \x1b[36m%s\x1b[37m\n", ext_wad_path);
        } else {
            printf("WTUB WAD:  \x1b[32mEmbedded (%u bytes)\x1b[37m\n", (unsigned)wad_sz);
        }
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
                } else if (confirm_prompt(
                    "Would you like to install WiiTube Channel to your Wii?",
                    ext_wad_path ? ext_wad_path : "Installs the embedded WTUB forwarder channel to Wii NAND.",
                    "Make sure BootMii + Priiloader are installed first.")) {
                    install_wtub_wad(ext_wad_path);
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
