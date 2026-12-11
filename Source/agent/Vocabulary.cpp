#include "Vocabulary.h"

#include "ApiKeyStore.h"

namespace aa::agent
{

const std::vector<VocabularyEntry>& defaultVocabulary()
{
    /*
        The meanings are the prompt table's lines, verbatim. "warm" and "bright"
        are SAFE's measured curves (the means over 532 and 504 saved settings);
        the rest are SAFE's cluster descriptions (ACM MM 2016, fig. 2) where a
        word has one, plus the ranges mixing textbooks give, and are marked so.

        The second group, and the extra synonyms on the first, come from counting
        words in the Mix Evaluation Dataset (De Man and Reiss, DAFx 2017): 2,173
        listener comments tagged negative and spectral or dynamics. The counts in
        each source field are how many of those comments use the word. "dull" was
        in the suite's sentences and not in the table; "dark" and "muffled" are
        said more often than "dull"; "nasal", "tinny" and "presence" had no entry
        at all. The dynamics words are lookup-only: the table is EQ's, and the
        compressor has its own prompt section.
    */
    static const std::vector<VocabularyEntry> list
    {
        { "warm",   { "warmer", "warmth" },
          "low mids up, 250 to 500 Hz, with the top eased gently above 4 kHz. Not a bass boost.",
          "SAFE, 532 settings: broad boost peaking near 280 Hz, top eased above 4 kHz (ACM MM 2016 fig. 2)", true },
        { "bright", { "brighter", "brightness" },
          "presence and top up, 3 to 12 kHz, with the lows eased. The opposite of dull.",
          "SAFE, 504 settings: +5 dB near 3 kHz, shelf up to 12 kHz, lows down", true },
        { "thin",   { "thinner", "no body", "lacks body" },
          "the lows missing below 250 Hz, often with extra 2 to 5 kHz on top.",
          "SAFE cluster 8 (7 settings); textbook range", true },
        { "boxy",   { "box", "boxiness" },
          "too much between 500 Hz and 1 kHz. Not the same place as mud.",
          "SAFE, 4 settings, peak near 800 Hz; textbook range", true },
        { "muddy",  { "mud", "muddiness", "tubby", "woofy", "cloudy" },
          "too much around 250 Hz, with a dull top.",
          "SAFE, 5 settings; textbook range", true },
        { "boomy",  { "boom", "boominess" },
          "too much between 60 and 120 Hz.",
          "SAFE, 7 settings, peak near 80 Hz; textbook range", true },
        { "harsh",  { "harshness", "sharp", "edgy", "piercing" },
          "too much from 2 to 8 kHz, a band wide rather than one frequency.",
          "SAFE, 4 settings, 2 to 12 kHz up; textbook range", true },
        { "airy",   { "air", "needs air" },
          "the top above 8 kHz up. \"It needs air\" is a high shelf, not a presence bell.",
          "SAFE, 6 settings, 4 kHz and above up; textbook range", true },

        { "dull",   { "dark", "muffled", "veiled", "no top", "no sparkle" },
          "the top missing: a shelf down from somewhere between 4 and 8 kHz. The opposite of bright.",
          "Mix Evaluation Dataset: dark 78, muffled 62, dull 56 of 2,173 negative comments; textbook range", true },
        { "nasal",  { "nasally", "honky", "honk" },
          "too much between 800 Hz and 1.5 kHz, a band or two wide. Above boxy, below presence.",
          "Mix Evaluation Dataset: nasal 40; textbook range", true },
        { "tinny",  { "telephone", "phone", "radio", "cardboard", "walkie-talkie" },
          "both ends missing, the lows below 200 Hz and the top above 4 kHz, the mids left standing. Two shelves back up, not one.",
          "Mix Evaluation Dataset: tinny, telephone, radio, cardboard, small 60; textbook range", true },
        { "presence", { "present", "cut through" },
          "2 to 5 kHz. \"Lacks presence\" wants it up a little; \"too present\" wants it down. Narrower than harsh.",
          "Mix Evaluation Dataset: presence 57; textbook range", true },

        { "hollow", { "scooped" },
          "the mids missing, 500 Hz to 1.5 kHz: the inverse of boxy, and lower than the word suggests.",
          "Mix Evaluation Dataset: hollow, scooped 6; no SAFE cluster", false },
        { "sibilant", { "sibilance", "essy", "esses" },
          "5 to 8 kHz on a voice, on the consonants only: a de-esser's job. A narrow EQ cut there costs the air.",
          "Mix Evaluation Dataset: sibilance 10; textbook range", false },
        { "punch",  { "punchy", "impact", "lacks punch" },
          "transients: the hit through, the body held. A dynamics word: a slow attack or too much compression takes it, a faster attack and a lower ratio give it back. Not an EQ move.",
          "Mix Evaluation Dataset: punch 98, nearly always 'lacks punch'", false },
        { "squashed", { "overcompressed", "over-compressed", "pumping", "crushed", "lifeless" },
          "too much compression: little loudness range, pumping on the release. Less of it is the fix; when it is in the recording already, an expander helps a little and saying so helps more.",
          "Mix Evaluation Dataset: compress 209, pumping 23, flat or lifeless 69", false },
    };

    return list;
}

namespace
{
    juce::String key (const juce::String& word)
    {
        return word.trim().toLowerCase();
    }

    bool matches (const VocabularyEntry& entry, const juce::String& wanted)
    {
        if (key (entry.word) == wanted)
            return true;

        for (const auto& synonym : entry.synonyms)
            if (key (synonym) == wanted)
                return true;

        return false;
    }

    juce::var entryToVar (const VocabularyEntry& entry)
    {
        auto* object = new juce::DynamicObject();
        juce::var result (object);

        juce::Array<juce::var> synonyms;

        for (const auto& synonym : entry.synonyms)
            synonyms.add (synonym);

        object->setProperty ("word",     entry.word);
        object->setProperty ("synonyms", synonyms);
        object->setProperty ("meaning",  entry.meaning);
        object->setProperty ("source",   entry.source);
        object->setProperty ("core",     entry.core);

        return result;
    }

    /** False with a reason if the var is not a usable entry. */
    bool entryFromVar (const juce::var& v, VocabularyEntry& entry, juce::String& reason)
    {
        if (! v.isObject())
        {
            reason = "an entry is not an object";
            return false;
        }

        const auto word    = v.getProperty ("word",    {}).toString().trim();
        const auto meaning = v.getProperty ("meaning", {}).toString().trim();

        if (word.isEmpty() || meaning.isEmpty())
        {
            reason = "an entry needs a \"word\" and a \"meaning\"";
            return false;
        }

        entry.word    = word;
        entry.meaning = meaning;
        entry.source  = v.getProperty ("source", {}).toString().trim();
        entry.core    = static_cast<bool> (v.getProperty ("core", false));
        entry.synonyms.clear();

        if (const auto* synonyms = v.getProperty ("synonyms", {}).getArray())
            for (const auto& synonym : *synonyms)
                if (synonym.toString().trim().isNotEmpty())
                    entry.synonyms.add (synonym.toString().trim());

        return true;
    }
}

Vocabulary::Vocabulary()
    : list (defaultVocabulary())
{
}

const VocabularyEntry* Vocabulary::find (const juce::String& word) const
{
    const auto wanted = key (word);

    if (wanted.isEmpty())
        return nullptr;

    for (const auto& entry : list)
        if (matches (entry, wanted))
            return &entry;

    return nullptr;
}

bool Vocabulary::loadFile (const juce::File& file)
{
    error.clear();

    if (! file.existsAsFile())
    {
        error = "no such file: " + file.getFullPathName();
        return false;
    }

    const auto parsed = juce::JSON::parse (file.loadFileAsString());

    // An array of entries, or an object carrying one under "entries".
    const auto* array = parsed.isArray() ? parsed.getArray()
                                         : parsed.getProperty ("entries", {}).getArray();

    if (array == nullptr)
    {
        error = file.getFileName() + ": expected a JSON array of entries, or an object with \"entries\"";
        return false;
    }

    // Validate everything before touching the list, so a bad file changes nothing.
    std::vector<VocabularyEntry> incoming;

    for (const auto& v : *array)
    {
        VocabularyEntry entry;
        juce::String    reason;

        if (! entryFromVar (v, entry, reason))
        {
            error = file.getFileName() + ": " + reason;
            return false;
        }

        incoming.push_back (std::move (entry));
    }

    for (auto& entry : incoming)
    {
        const auto wanted = key (entry.word);
        auto replaced = false;

        for (auto& existing : list)
            if (key (existing.word) == wanted)
            {
                existing = entry;
                replaced = true;
                break;
            }

        if (! replaced)
            list.push_back (std::move (entry));
    }

    return true;
}

bool Vocabulary::writeTemplateIfMissing (const juce::File& file) const
{
    if (file.existsAsFile())
        return true;

    auto* object = new juce::DynamicObject();
    juce::var document (object);

    object->setProperty ("comment",
        "This plugin's vocabulary. Entries with \"core\": true go into the model's system prompt "
        "as a table; every entry is reachable through the lookup_vocabulary tool. An entry is a "
        "rule the model applies literally, so keep a meaning to one line and say where it "
        "comes from. Edit, add, or remove; the defaults come back if this file is deleted.");

    juce::Array<juce::var> entries;

    for (const auto& entry : defaultVocabulary())
        entries.add (entryToVar (entry));

    object->setProperty ("entries", entries);

    file.getParentDirectory().createDirectory();

    return file.replaceWithText (juce::JSON::toString (document));
}

void Vocabulary::loadOrCreate (const juce::File& file)
{
    if (file.existsAsFile())
    {
        if (! loadFile (file))
        {
            DBG ("vocabulary: " << error);
        }

        return;
    }

    if (! writeTemplateIfMissing (file))
    {
        DBG ("vocabulary: could not write " << file.getFullPathName());
    }
}

void Vocabulary::reset()
{
    list = defaultVocabulary();
    error.clear();
}

juce::String Vocabulary::describeCoreTable() const
{
    juce::String table;

    for (const auto& entry : list)
    {
        if (! entry.core)
            continue;

        if (table.isNotEmpty())
            table << "\n";

        table << "  " << entry.word.paddedRight (' ', 9) << entry.meaning;
    }

    return table;
}

juce::File Vocabulary::defaultFile()
{
    return ApiKeyStore::storageOptions().getDefaultFile()
               .getParentDirectory()
               .getChildFile ("audio_agents.vocabulary.json");
}

Vocabulary& vocabulary()
{
    static Vocabulary instance;
    return instance;
}

} // namespace aa::agent
