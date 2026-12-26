// A local world saved inside its VFS project ("project" persistence). SQLite works on a copy in a working directory; the
// project's entries are the saved world. A stamp ties the two: a working copy that carries the project's stamp is as new
// or newer (the program may have ended before saving) and is kept, any other is replaced by the project's save.
#pragma once

#include "creation/assets/ProjectSession.h"

namespace ce::runtime
{
inline bool RestoreProjectWorld(const creation::assets::ProjectSession& project, const juce::String& root,
                                const juce::File& directory, juce::String& error)
{
    if (!directory.createDirectory()) { error = "Cannot create the world's working folder."; return false; }
    const auto index = root + "/save.txt";
    if (!project.containsEntry(index)) return true;
    juce::MemoryBlock data;
    if (!project.readEntry(index, data)) { error = "Cannot read the world saved in the project."; return false; }
    auto lines = juce::StringArray::fromLines(data.toString());
    lines.removeEmptyStrings();
    if (lines.size() < 2) { error = "The world saved in the project is incomplete."; return false; }
    const auto stamp = directory.getChildFile(".vfs-stamp");
    if (stamp.loadFileAsString() == lines[0]) return true;
    for (const auto& file : directory.findChildFiles(juce::File::findFiles, false))
        if (!file.deleteFile()) { error = "The world's working folder is in use."; return false; }
    for (int i = 1; i < lines.size(); ++i) {
        juce::MemoryBlock bytes;
        if (lines[i].containsAnyOf("/\\:") || !project.readEntry(root + "/" + lines[i], bytes)
            || !directory.getChildFile(lines[i]).replaceWithData(bytes.getData(), bytes.getSize())) {
            error = "Cannot restore the world saved in the project.";
            return false;
        }
    }
    return stamp.replaceWithText(lines[0]);
}

// Call with the world's store closed (or idle).
inline bool SaveProjectWorld(creation::assets::ProjectSession& project, const juce::String& root,
                             const juce::File& directory, juce::String& error)
{
    const auto stamp = juce::Uuid().toString();
    juce::String index = stamp + "\n";
    for (const auto& file : directory.findChildFiles(juce::File::findFiles, false)) {
        const auto name = file.getFileName();
        if (name == ".vfs-stamp" || name.endsWith("-shm")) continue;
        juce::MemoryBlock bytes;
        if (!file.loadFileAsData(bytes)) { error = "Cannot read " + name + "."; return false; }
        if (bytes.getSize() == 0) continue;
        if (!project.writeEntry(root + "/" + name, bytes, juce::Time::getCurrentTime(), 1)) {
            error = project.getLastWriteError();
            return false;
        }
        index << name << "\n";
    }
    if (!project.writeEntry(root + "/save.txt", juce::MemoryBlock(index.toRawUTF8(), index.getNumBytesAsUTF8()))) {
        error = project.getLastWriteError();
        return false;
    }
    return directory.getChildFile(".vfs-stamp").replaceWithText(stamp);
}
} // namespace ce::runtime
