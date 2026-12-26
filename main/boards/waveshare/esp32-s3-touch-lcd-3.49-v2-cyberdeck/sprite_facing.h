// Which way an SD pose frame set faces (pure C++, host-tested).
//
// The firmware's built-in art faces right (or the viewer). Hand-made vpet-style
// sheets usually face LEFT, and frame sets converted before PR #32 kept the
// sheet's direction, so the pet ate with its back to the food and fired away
// from the foe. Each frame set may say how it faces in a facing.txt ("left" /
// "right", first word, case ignored); else /sdcard/tama_sprites/facing.txt;
// else it is taken as facing left. tools/convert_tama_sprites.py writes
// "right" into every folder it makes (it turns frames to face right).
#pragma once

#include <cctype>
#include <cstddef>

namespace tama {

enum class Facing : signed char { kUnknown = -1, kRight = 0, kLeft = 1 };

// First word of a facing.txt. Anything else (or empty) is kUnknown.
inline Facing ParseFacing(const char* text, size_t len) {
    if (text == nullptr) {
        return Facing::kUnknown;
    }
    size_t i = 0;
    if (len >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        i = 3;  // UTF-8 BOM (Windows Notepad)
    }
    while (i < len && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n')) {
        i++;
    }
    char word[8] = {};
    size_t n = 0;
    while (i < len && n < sizeof(word) - 1 && std::isalpha(static_cast<unsigned char>(text[i]))) {
        word[n++] = static_cast<char>(std::tolower(static_cast<unsigned char>(text[i++])));
    }
    if (i < len && std::isalpha(static_cast<unsigned char>(text[i]))) {
        return Facing::kUnknown;  // longer word
    }
    auto eq = [&](const char* w) {
        size_t k = 0;
        while (w[k] != 0 && k < n && word[k] == w[k]) {
            k++;
        }
        return w[k] == 0 && k == n;
    };
    if (eq("left") || eq("l")) {
        return Facing::kLeft;
    }
    if (eq("right") || eq("r")) {
        return Facing::kRight;
    }
    return Facing::kUnknown;
}

// Folder marker, else the root marker, else left.
constexpr bool FacesLeft(Facing folder, Facing root) {
    return folder != Facing::kUnknown ? folder == Facing::kLeft
           : root != Facing::kUnknown ? root == Facing::kLeft
                                      : true;
}

// Mirror flag for a Blit so the art faces the logical direction.
constexpr bool MirrorFor(bool want_left, bool art_faces_left) { return want_left != art_faces_left; }

// Projectiles (PR #46): every TAMA shot (fx/shot_NN.bin, <species>/shot.bin)
// and every SD RPG proj_NN.bin is drawn pointing LEFT ("<-") unless its
// index.txt entry says "right". A shot must point where it travels:
//   left-facing art:  dx < 0 -> no mirror,  dx > 0 -> mirror
//   right-facing art: dx > 0 -> no mirror,  dx < 0 -> mirror
// dx == 0 counts as travelling right. Before PR #46 the TAMA page mirrored
// the foe's shot and not the pet's, so both flew backwards.
constexpr bool ProjectileFlip(bool art_faces_left, int dx) { return MirrorFor(dx < 0, art_faces_left); }
// Native facing of SD projectile art: left unless the entry says right.
constexpr bool ProjectileArtFacesLeft(Facing tag) { return tag != Facing::kRight; }

}  // namespace tama
