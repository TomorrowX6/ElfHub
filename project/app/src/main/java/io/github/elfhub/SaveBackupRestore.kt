package io.github.elfhub

import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.Locale
import java.util.zip.CRC32
import java.util.zip.ZipFile

internal object SaveBackupRestore {
    private val diagnosticLogFileNames = setOf("crash.log", "crash_history.log", "last_error.log")

    internal fun isDiagnosticLogFile(name: String): Boolean =
        name.lowercase(Locale.ROOT) in diagnosticLogFileNames

    internal fun isPreservedDirectoryName(name: String): Boolean =
        name.equals("screenshots", ignoreCase = true)

    @JvmOverloads
    fun restore(
        backup: File,
        saveDir: File,
        beforeSwap: () -> Unit = {},
        rename: (File, File) -> Boolean = { from, to -> from.renameTo(to) },
        createDirectory: (File) -> Boolean = { it.mkdir() }
    ): Int {
        if (!backup.isFile || backup.length() <= 0L) {
            throw IOException("Backup archive does not exist or is empty")
        }
        val parent = saveDir.absoluteFile.parentFile
            ?: throw IOException("Save directory has no parent")
        if (!parent.isDirectory && !parent.mkdirs()) {
            throw IOException("Cannot create save parent directory: $parent")
        }
        val staging = Files.createTempDirectory(parent.toPath(), ".restore_staging_").toFile()
        var old: File? = null
        var oldPlaceholder: File? = null
        try {
            val root = staging.canonicalFile
            var count = 0
            ZipFile(backup).use { zip ->
                val entries = zip.entries()
                val buffer = ByteArray(DEFAULT_BUFFER_SIZE)
                while (entries.hasMoreElements()) {
                    val entry = entries.nextElement()
                    if (entry.isDirectory) continue
                    val rel = entry.name.replace('\\', '/').removePrefix("SaveData/").trimStart('/')
                    val topSegment = rel.substringBefore('/')
                    val leafName = rel.substringAfterLast('/')
                    val skipEntry = rel.isEmpty() ||
                        rel.startsWith(".") ||
                        isDiagnosticLogFile(leafName) ||
                        isPreservedDirectoryName(topSegment)
                    val dst = if (skipEntry) null else File(root, rel).canonicalFile
                    if (dst != null && !dst.path.startsWith(root.path + File.separator)) {
                        throw IOException("Unsafe path in backup archive: ${entry.name}")
                    }
                    if (dst != null) {
                        val dstParent = dst.parentFile
                        if (dstParent != null && !dstParent.isDirectory && !dstParent.mkdirs()) {
                            throw IOException("Cannot create staging directory")
                        }
                    }
                    val crc = CRC32()
                    var written = 0L
                    val output = dst?.outputStream()?.buffered()
                    try {
                        zip.getInputStream(entry).buffered().use { input ->
                            while (true) {
                                val read = input.read(buffer)
                                if (read < 0) break
                                crc.update(buffer, 0, read)
                                written += read
                                output?.write(buffer, 0, read)
                            }
                        }
                    } finally {
                        output?.close()
                    }
                    if (written != entry.size || crc.value != entry.crc) {
                        throw IOException("Corrupt entry in backup archive: ${entry.name}")
                    }
                    if (dst != null) {
                        if (entry.time > 0L) {
                            dst.setLastModified(entry.time)
                        }
                        count++
                    }
                }
            }
            beforeSwap()
            if (saveDir.exists()) {
                val liveEntries = saveDir.listFiles()
                    ?: throw IOException("Cannot list original saves")
                fun copyFilePreservingTime(source: File, destination: File) {
                    val dstParent = destination.parentFile
                    if (dstParent != null && !dstParent.isDirectory && !dstParent.mkdirs()) {
                        throw IOException("Cannot create staging directory: $dstParent")
                    }
                    source.copyTo(destination, overwrite = true)
                    val mtime = source.lastModified()
                    if (mtime > 0L) {
                        destination.setLastModified(mtime)
                    }
                }
                fun copyStrictly(source: File, destination: File) {
                    if (source.isDirectory) {
                        if (!createDirectory(destination)) {
                            throw IOException("Cannot create hidden save directory: $destination")
                        }
                        val children = source.listFiles()
                            ?: throw IOException("Cannot list hidden save directory: $source")
                        for (child in children) {
                            copyStrictly(child, File(destination, child.name))
                        }
                    } else {
                        copyFilePreservingTime(source, destination)
                    }
                }
                fun hasFileAncestor(dir: File, stopAt: File): Boolean {
                    var cur: File? = dir
                    while (cur != null && cur != stopAt) {
                        if (cur.exists() && !cur.isDirectory) return true
                        cur = cur.parentFile
                    }
                    return false
                }
                fun preserveDiagnosticLogs(sourceDir: File, targetDir: File, isRoot: Boolean) {
                    val children = sourceDir.listFiles()
                        ?: throw IOException("Cannot list original saves: $sourceDir")
                    for (child in children) {
                        if (child.name.startsWith(".")) continue
                        if (isRoot && child.isDirectory && isPreservedDirectoryName(child.name)) continue
                        val dst = File(targetDir, child.name)
                        if (child.isDirectory) {
                            preserveDiagnosticLogs(child, dst, isRoot = false)
                        } else if (child.isFile && isDiagnosticLogFile(child.name)) {
                            val dstParent = dst.parentFile
                            if (dst.isDirectory || (dstParent != null && hasFileAncestor(dstParent, staging))) continue
                            copyFilePreservingTime(child, dst)
                        }
                    }
                }
                for (entry in liveEntries.filter {
                    it.name.startsWith(".") || (it.isDirectory && isPreservedDirectoryName(it.name))
                }) {
                    copyStrictly(entry, File(staging, entry.name))
                }
                preserveDiagnosticLogs(saveDir, staging, isRoot = true)
            }
            if (saveDir.exists()) {
                val oldDir = Files.createTempDirectory(parent.toPath(), ".restore_old_").toFile()
                oldPlaceholder = oldDir
                if (!oldDir.delete()) {
                    throw IOException("Cannot move original saves aside")
                }
                oldPlaceholder = null
                if (!rename(saveDir, oldDir)) {
                    throw IOException("Cannot move original saves aside")
                }
                old = oldDir
            }
            try {
                if (!rename(staging, saveDir)) throw IOException("Cannot install restored saves")
            } catch (failure: Throwable) {
                val savedOld = old
                if (savedOld != null) {
                    try {
                        if (rename(savedOld, saveDir)) {
                            old = null
                        } else {
                            throw IOException("Original saves retained at ${savedOld.path}; rollback failed")
                        }
                    } catch (rollbackFailure: Throwable) {
                        failure.addSuppressed(rollbackFailure)
                    }
                }
                throw failure
            }
            // The swap is committed. Cleanup must not turn success into a failed restore.
            try {
                old?.deleteRecursively()
            } catch (_: Exception) {
            }
            return count
        } finally {
            try {
                oldPlaceholder?.deleteRecursively()
            } catch (_: Exception) {
            }
            try {
                staging.deleteRecursively()
            } catch (_: Exception) {
            }
        }
    }

    /**
     * Deletes user save files in [saveDir] while preserving hidden metadata (e.g. `.settings`),
     * ElfHub's `Screenshots/` directory, and diagnostic log files (including nested ones and
     * their modification times).
     */
    fun clearSaveFiles(saveDir: File) {
        if (!saveDir.isDirectory) return
        fun clearDir(dir: File, isRoot: Boolean): Boolean {
            val children = dir.listFiles()
                ?: throw IOException("Cannot list save directory: $dir")
            var preservedAny = false
            for (child in children) {
                if (child.name.startsWith(".")) {
                    preservedAny = true
                    continue
                }
                if (isRoot && child.isDirectory && isPreservedDirectoryName(child.name)) {
                    preservedAny = true
                    continue
                }
                if (child.isDirectory) {
                    val childPreserved = clearDir(child, isRoot = false)
                    if (childPreserved) {
                        preservedAny = true
                    } else if (!child.delete() && child.exists()) {
                        throw IOException("Failed to delete save directory: ${child.name}")
                    }
                } else if (isDiagnosticLogFile(child.name)) {
                    preservedAny = true
                } else {
                    if (!child.delete() && child.exists()) {
                        throw IOException("Failed to delete save file: ${child.name}")
                    }
                }
            }
            return preservedAny || isRoot
        }
        clearDir(saveDir, isRoot = true)
    }
}
