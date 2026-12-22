#include "donor.h"

#include "../shared/title_files.h"
#include "../shared/title_id.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define SW2_APP_ID_MIN 0x0400000000010000ull
#define SW2_APP_ID_MAX 0x04FFFFFFFFFFF000ull

static bool joinRoot(const char* root, const char* relative, char* out,
                     size_t cap) {
    const int written = snprintf(out, cap, "%s%s", root, relative);
    return written > 0 && (size_t)written < cap;
}

static bool siblingCodeInfoPath(const char* npdm_path, char* out,
                                size_t cap) {
    const char* slash = strrchr(npdm_path, '/');
    if (!slash) {
        return false;
    }
    const size_t dir_len = (size_t)(slash - npdm_path);
    static const char name[] = "codeinfo.bin";
    if (dir_len + 1u + sizeof(name) > cap) {
        return false;
    }
    memcpy(out, npdm_path, dir_len);
    out[dir_len] = '/';
    memcpy(out + dir_len + 1u, name, sizeof(name));
    return true;
}

static bool readSiblingCodeInfo(const char* npdm_path,
                                uint8_t out[NCA_CODE_INFO_BYTES]) {
    char path[DONOR_PATH_CAP];
    if (!siblingCodeInfoPath(npdm_path, path, sizeof(path))) {
        return false;
    }
    FILE* file = fopen(path, "rb");
    if (!file) {
        return false;
    }
    bool ok = false;
    if (fseek(file, 0, SEEK_END) == 0 && ftell(file) == (long)NCA_CODE_INFO_BYTES &&
        fseek(file, 0, SEEK_SET) == 0 &&
        fread(out, 1u, NCA_CODE_INFO_BYTES, file) == NCA_CODE_INFO_BYTES) {
        ok = true;
    }
    fclose(file);
    return ok;
}

static bool readCandidate(const char* path, DonorNpdm* out) {
    out->has_code_info = false;
    memset(out->code_info, 0, sizeof(out->code_info));
    FILE* file = fopen(path, "rb");
    if (!file) {
        return false;
    }
    bool ok = false;
    if (fseek(file, 0, SEEK_END) != 0) {
        goto cleanup;
    }
    const long size = ftell(file);
    if (size < 0x80 || size > (long)NPDM_MAX_BYTES ||
        fseek(file, 0, SEEK_SET) != 0) {
        goto cleanup;
    }
    if (fread(out->npdm, 1u, (size_t)size, file) != (size_t)size) {
        goto cleanup;
    }
    NpdmInfo info;
    if (!npdmInspect(out->npdm, (size_t)size, &info) ||
        !npdmIsDonorApplication(&info)) {
        goto cleanup;
    }
    const uint64_t low = info.program_id_min > SW2_APP_ID_MIN
                             ? info.program_id_min
                             : SW2_APP_ID_MIN;
    const uint64_t high = info.program_id_max < SW2_APP_ID_MAX
                              ? info.program_id_max
                              : SW2_APP_ID_MAX;
    const uint64_t aligned =
        (low + MOUNTER_TITLE_ID_STRIDE - 1u) &
        ~(MOUNTER_TITLE_ID_STRIDE - 1u);
    if (aligned > high) {
        goto cleanup;
    }

    out->npdm_size = (size_t)size;
    out->info = info;
    out->has_code_info = readSiblingCodeInfo(path, out->code_info) &&
                         out->code_info[NCA_CODE_INFO_SIGNED_OFFSET] == 1u;
    const int written = snprintf(out->path, sizeof(out->path), "%s", path);
    ok = written > 0 && (size_t)written < sizeof(out->path);

cleanup:
    fclose(file);
    return ok;
}

static bool tryPath(const char* root, const char* relative, DonorNpdm* out) {
    char path[DONOR_PATH_CAP];
    return joinRoot(root, relative, path, sizeof(path)) &&
           readCandidate(path, out);
}

static int compareNames(const char* a, const char* b) {
    const unsigned char* left = (const unsigned char*)a;
    const unsigned char* right = (const unsigned char*)b;
    while (*left != '\0' && *left == *right) {
        left++;
        right++;
    }
    return (int)*left - (int)*right;
}

/* Host folders are /switch/seedswap/hosts/<title-id>/main.npdm. */
static bool scanHosts(const char* root, const char* relative, DonorNpdm* out) {
    char hosts[DONOR_PATH_CAP];
    if (!joinRoot(root, relative, hosts, sizeof(hosts))) {
        return false;
    }
    DIR* directory = opendir(hosts);
    if (!directory) {
        return false;
    }
    char names[32][128];
    size_t count = 0;
    struct dirent* entry;
    while ((entry = readdir(directory)) != NULL && count < 32u) {
        if (entry->d_name[0] == '.' || strlen(entry->d_name) >= 128u) {
            continue;
        }
        memcpy(names[count], entry->d_name, strlen(entry->d_name) + 1u);
        count++;
    }
    closedir(directory);

    for (size_t i = 1; i < count; i++) {
        char current[128];
        memcpy(current, names[i], sizeof(current));
        size_t j = i;
        while (j > 0u && compareNames(names[j - 1u], current) > 0) {
            memcpy(names[j], names[j - 1u], 128u);
            j--;
        }
        memcpy(names[j], current, sizeof(current));
    }

    for (size_t i = 0; i < count; i++) {
        char path[DONOR_PATH_CAP];
        const int written = snprintf(path, sizeof(path), "%s/%s/main.npdm",
                                     hosts, names[i]);
        if (written <= 0 || (size_t)written >= sizeof(path)) {
            continue;
        }
        if (readCandidate(path, out)) {
            return true;
        }
    }
    return false;
}

bool donorLoadCached(const char* sd_root, DonorNpdm* out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const char* root = (sd_root && sd_root[0]) ? sd_root : "sdmc:";
    return tryPath(root, MOUNTER_CONFIG_PATH "/donor.npdm", out);
}

bool donorScan(const char* sd_root, DonorNpdm* out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const char* root = (sd_root && sd_root[0]) ? sd_root : "sdmc:";

    static const char* const direct_paths[] = {
        MOUNTER_CONFIG_PATH "/donor.npdm",
        "/switch/sw2-nro-forwarder/main.npdm",
        "/switch/main.npdm",
        "/main.npdm",
    };
    for (size_t i = 0; i < sizeof(direct_paths) / sizeof(direct_paths[0]);
         i++) {
        if (tryPath(root, direct_paths[i], out)) {
            return true;
        }
    }
    return scanHosts(root, "/switch/seedswap/hosts", out) ||
           scanHosts(root, "/seedswap/hosts", out);
}

bool donorWriteSd(const char* sd_root, const DonorNpdm* donor) {
    if (!donor || !donor->has_code_info || donor->npdm_size == 0u ||
        donor->npdm_size > NPDM_MAX_BYTES) {
        return false;
    }
    const char* root = (sd_root && sd_root[0]) ? sd_root : "sdmc:";
    static const char* const names[] = {
        MOUNTER_CONFIG_PATH "/donor.npdm",
        MOUNTER_CONFIG_PATH "/codeinfo.bin",
    };
    const uint8_t* const data[] = {donor->npdm, donor->code_info};
    const size_t sizes[] = {donor->npdm_size, sizeof(donor->code_info)};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char path[DONOR_PATH_CAP];
        if (!joinRoot(root, names[i], path, sizeof(path))) {
            return false;
        }
        FILE* file = fopen(path, "wb");
        if (!file) {
            return false;
        }
        const bool ok = fwrite(data[i], 1u, sizes[i], file) == sizes[i];
        if (fclose(file) != 0 || !ok) {
            return false;
        }
    }
    return true;
}

bool donorAllowsTitleId(const DonorNpdm* donor, uint64_t title_id) {
    return donor && npdmTitleIdInRange(&donor->info, title_id) &&
           title_id != donor->info.host_program_id &&
           (title_id & (MOUNTER_TITLE_ID_STRIDE - 1u)) == 0u;
}

uint64_t donorTitleBase(const DonorNpdm* donor) {
    if (!donor) {
        return 0;
    }
    if (donorAllowsTitleId(donor, MOUNTER_TITLE_ID_BASE)) {
        return MOUNTER_TITLE_ID_BASE;
    }
    uint64_t low = donor->info.program_id_min > SW2_APP_ID_MIN
                       ? donor->info.program_id_min
                       : SW2_APP_ID_MIN;
    low = (low + MOUNTER_TITLE_ID_STRIDE - 1u) &
          ~(MOUNTER_TITLE_ID_STRIDE - 1u);
    const uint64_t high = donor->info.program_id_max < SW2_APP_ID_MAX
                              ? donor->info.program_id_max
                              : SW2_APP_ID_MAX;
    if (low > high) {
        return 0;
    }
    if (low == donor->info.host_program_id) {
        if (low > high - MOUNTER_TITLE_ID_STRIDE) {
            return 0;
        }
        low += MOUNTER_TITLE_ID_STRIDE;
    }
    return low;
}

bool donorPatchForTitle(const DonorNpdm* donor, uint64_t title_id,
                        uint8_t* out, size_t out_cap, size_t* out_size) {
    return donor && donorAllowsTitleId(donor, title_id) &&
           npdmPatchProgramId(donor->npdm, donor->npdm_size, title_id, out,
                              out_cap, out_size);
}
