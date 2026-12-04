#pragma once

#include <vector>

#include <juce_core/juce_core.h>

namespace aa::agent
{

/*
    What the plugin's words mean, as a table the user can edit.

    The system prompt carries a short table of timbre words - warm, bright, boxy -
    and where each one points. That table is this plugin's promise about its
    vocabulary, and the first restore battery showed why it has to be explicit:
    left to its own reading the model put "boxy" an octave low and gave "warm" no
    top roll-off, and every one of those was consistent, so it was a definition
    that differed, not a mistake.

    The entries live here rather than in the prompt text so that one file is the
    source for both the prompt table (core entries) and the lookup_vocabulary tool
    (every entry), and so a user can add or change a word without a rebuild. An
    entry is a rule the model applies literally; the defaults are the words with a
    measured or textbook meaning, no more.

    Provenance: the SAFE project (Stables, Enderby, De Man, Fazekas, Reiss; ISMIR
    2014, ACM MM 2016; Stasis, BCU thesis) recorded 1,700 EQ settings with the word
    the engineer used. Only "warm" (532) and "bright" (504) have enough settings to
    call measured; the rest come from SAFE's cluster descriptions and the ranges
    mixing textbooks repeat, and each entry's `source` says which.
*/
struct VocabularyEntry
{
    juce::String      word;
    juce::StringArray synonyms;
    juce::String      meaning;      ///< one line, in the prompt table's style
    juce::String      source;       ///< one line: where the meaning comes from
    bool              core = false; ///< in the system prompt's table, not just the lookup
};

/** The entries shipped with the plugin. */
const std::vector<VocabularyEntry>& defaultVocabulary();

class Vocabulary
{
public:
    /** Starts as the defaults. */
    Vocabulary();

    const std::vector<VocabularyEntry>& entries() const noexcept { return list; }

    /** Case-insensitive, by word or synonym. Null if the word is not defined. */
    const VocabularyEntry* find (const juce::String& word) const;

    /** Merges a JSON file over the defaults: an entry with a known word replaces
        it, a new word is added. The file is either an array of entries or an
        object with an "entries" array (the template written by
        writeTemplateIfMissing is the latter, so it can carry a comment). A file
        that does not parse, or an entry without a word and a meaning, leaves the
        defaults untouched and is reported by lastError(). Returns false then.
    */
    bool loadFile (const juce::File&);

    /** Writes the defaults as an editable template. True if the file now exists. */
    bool writeTemplateIfMissing (const juce::File&) const;

    /** Load the file if it exists, otherwise write the template and keep the
        defaults. Never throws; the DBG log carries any error.
    */
    void loadOrCreate (const juce::File&);

    /** Back to the defaults. */
    void reset();

    juce::String lastError() const { return error; }

    /** The current entries as a JSON array. */
    juce::var toJson() const;

    /** The system prompt's table, generated from the core entries so the prompt
        and the file cannot drift: two-space indent, the word padded, the meaning.
    */
    juce::String describeCoreTable() const;

    /** Next to the settings file, under the user's app-data directory. */
    static juce::File defaultFile();

private:
    std::vector<VocabularyEntry> list;
    juce::String                 error;
};

/** The process-wide vocabulary.

    A singleton, on purpose. The plugin loads one file at startup, the tests and
    the probes use the defaults, and the only reader is the tool layer. Threading
    it through ToolContext would touch every fake, probe and test for a table
    that never changes after load, and buy nothing: a test that wants a different
    vocabulary loads one and resets afterwards.
*/
Vocabulary& vocabulary();

} // namespace aa::agent
