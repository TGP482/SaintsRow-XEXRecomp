// PC wording: the game's text loses its Xbox, Xbox Live and console wording as the string table hands it out. Every
// swap is shorter than what it replaces, so the table's own copy is edited in place, once per string.
#include <span>
#include <string>
#include <string_view>

#include "app/app.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

struct Swap {
    std::u16string_view from;
    std::u16string_view to;
};

// longer phrases first, so a shorter one never splits them
constexpr Swap kEnglish[] = {
    {u"Xbox 360 controller", u"controller"},
    {u"Xbox Live Marketplace", u"online store"},
    {u"an Xbox Live Gold Membership", u"an online membership"},
    {u"the Xbox Dashboard", u"Windows"},
    {u"XBOX GUIDE PLAYLIST", u"SYSTEM PLAYLIST"},
    {u"Xbox Playlist", u"PC Playlist"},
    {u"another Xbox 360", u"another PC"},
    {u"Please don't turn off your console.", u"Please don't close the game."},
    {u"per console", u"per PC"},
    {u"signed in to Xbox Live", u"signed in online"},
    {u"From Xbox Live", u"Online"},
    {u"To Xbox Live", u"Online"},
    {u"on Xbox Live(R)", u"online"},
    {u"on Xbox Live", u"online"},
    {u"to Xbox Live", u"online"},
    {u"Xbox Live", u"Online"},
    {u"XBOX LIVE", u"ONLINE"},
    {u"Xbox 360", u"PC"},
    {u"Xbox", u"PC"},
};

constexpr Swap kFrench[] = {
    {u"la manette Xbox 360", u"la manette"},
    {u"au Marché Xbox Live", u"à la boutique"},
    {u"du Marché Xbox Live", u"de la boutique"},
    {u"l'adhésion Xbox Live Gold", u"un abonnement"},
    {u"l'Interface Xbox", u"Windows"},
    {u"GUIDE PLAYLIST XBOX", u"PLAYLIST SYSTÈME"},
    {u"Playlist Xbox", u"Playlist PC"},
    {u"une autre Xbox 360", u"un autre PC"},
    {u"N'éteignez pas votre console.", u"Ne fermez pas le jeu."},
    {u"Ne pas éteindre la console.", u"Ne pas fermer le jeu."},
    {u"ne pas éteindre votre console", u"ne pas fermer le jeu"},
    {u"sur la même console", u"sur le même PC"},
    {u"sur Xbox Live(R)", u"en ligne"},
    {u"à Xbox Live", u"en ligne"},
    {u"sur Xbox Live", u"en ligne"},
    {u"avec Xbox Live", u"en ligne"},
    {u"Xbox Live", u"En ligne"},
    {u"XBOX LIVE", u"EN LIGNE"},
    {u"Xbox 360", u"PC"},
    {u"Xbox", u"PC"},
};

constexpr Swap kGerman[] = {
    {u"den Xbox 360 Controller", u"den Controller"},
    {u"Xbox Live-Marktplatz", u"Online-Shop"},
    {u"die Xbox Live Gold-Mitgliedschaft", u"eine Online-Mitgliedschaft"},
    {u"die Xbox Steuerung", u"Windows"},
    {u"XBOX GUIDE-PLAYLISTE", u"SYSTEM-PLAYLISTE"},
    {u"Xbox Playliste", u"PC-Playliste"},
    {u"einer anderen Xbox 360", u"einem anderen PC"},
    {u"Bitte schalten Sie Ihre Konsole nicht aus.", u"Bitte schließen Sie das Spiel nicht."},
    {u"Bitte die Konsole nicht ausschalten.", u"Bitte das Spiel nicht schließen."},
    {u"pro Konsole", u"pro PC"},
    {u"Innerhalb Xbox Live(R)", u"Online"},
    {u"bei Xbox Live", u"online"},
    {u"über Xbox Live", u"online"},
    {u"mit Xbox Live", u"online"},
    {u"Xbox Live", u"Online"},
    {u"XBOX LIVE", u"ONLINE"},
    {u"Xbox 360", u"PC"},
    {u"Xbox", u"PC"},
};

constexpr Swap kItalian[] = {
    {u"il controller Xbox 360", u"il controller"},
    {u"Marketplace Xbox Live", u"negozio online"},
    {u"un abbonamento Xbox Live Gold", u"un abbonamento online"},
    {u"devi usare Xbox Dashboard", u"devi usare Windows"},
    {u"GUIDA XBOX: ELENCO DI RIPRODUZIONE", u"ELENCO DI RIPRODUZIONE PC"},
    {u"Elenco di riproduzione Xbox", u"Elenco di riproduzione PC"},
    {u"un'altra console Xbox 360", u"un altro PC"},
    {u"Non spegnere la console.", u"Non chiudere il gioco."},
    {u"un singolo Xbox 360", u"un singolo PC"},
    {u"su Xbox Live(R)", u"online"},
    {u"a Xbox Live", u"online"},
    {u"su Xbox Live", u"online"},
    {u"Xbox Live", u"Online"},
    {u"XBOX LIVE", u"ONLINE"},
    {u"Xbox 360", u"PC"},
    {u"Xbox", u"PC"},
};

constexpr Swap kSpanish[] = {
    {u"el Mando Xbox 360", u"el mando"},
    {u"Bazar Xbox Live", u"tienda en línea"},
    {u"una suscripción a Xbox Live Gold", u"una suscripción en línea"},
    {u"la Interfaz Xbox", u"Windows"},
    {u"GUÍA XBOX LISTA DE REPRODUCCIÓN", u"LISTA DE REPRODUCCIÓN DEL PC"},
    {u"Lista de reproducción de Xbox", u"Lista de reproducción del PC"},
    {u"otra Xbox 360", u"otro PC"},
    {u"No apagues tu consola.", u"No cierres el juego."},
    {u"No apagues la consola.", u"No cierres el juego."},
    {u"por consola", u"por PC"},
    {u"en Xbox Live(R)", u"en línea"},
    {u"en Xbox Live", u"en línea"},
    {u"a Xbox Live", u"en línea"},
    {u"con Xbox Live", u"en línea"},
    {u"Xbox Live", u"En línea"},
    {u"XBOX LIVE", u"EN LÍNEA"},
    {u"Xbox 360", u"PC"},
    {u"Xbox", u"PC"},
};

template <size_t N>
constexpr bool Shrinks(const Swap (&swaps)[N]) {
    for (const Swap& s : swaps) {
        if (s.to.size() > s.from.size()) return false;
    }
    return true;
}
static_assert(Shrinks(kEnglish) && Shrinks(kFrench) && Shrinks(kGerman) && Shrinks(kItalian) && Shrinks(kSpanish));

std::span<const Swap> Swaps() {
    switch (app::BootLanguage()) {
        case app::kFrench: return kFrench;
        case app::kGerman: return kGerman;
        case app::kItalian: return kItalian;
        case app::kSpanish: return kSpanish;
        default: return kEnglish;
    }
}

constexpr uint32_t kMaxUnits = 4096;

std::u16string ReadText(uint32_t text) {
    std::u16string s;
    for (uint16_t c; s.size() < kMaxUnits && (c = R16(text + uint32_t(s.size()) * 2));) s += char16_t(c);
    return s;
}

void ToPc(uint32_t text) {
    std::u16string s = ReadText(text);
    if (s.find(u"box") == std::u16string::npos && s.find(u"BOX") == std::u16string::npos &&
        s.find(u"onsol") == std::u16string::npos) {
        return;
    }
    bool changed = false;
    for (const Swap& swap : Swaps()) {
        for (size_t at; (at = s.find(swap.from)) != std::u16string::npos;) {
            s.replace(at, swap.from.size(), swap.to);
            changed = true;
        }
    }
    if (!changed) return;
    for (size_t i = 0; i < s.size(); i++) W16(text + uint32_t(i) * 2, uint16_t(s[i]));
    W16(text + uint32_t(s.size()) * 2, 0);
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Strings_Find));

// (table, key hash) the UTF-16 text in the table, 0 when it has none
PPC_FUNC(GUEST(Strings_Find)) {
    GUEST_ORIG(Strings_Find)(ctx, base);
    if (uint32_t text = uint32_t(ctx.r[3])) ToPc(text);
}
