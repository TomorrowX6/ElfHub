package io.github.elfhub

import java.io.File
import java.io.RandomAccessFile
import java.nio.charset.Charset
import java.nio.file.Files
import java.nio.file.LinkOption
import java.util.Locale

enum class ElfEngine(val id: String, val displayName: String) {
    AI5WIN("ai5win", "AI5WIN"),
    AI6WIN("ai6win", "AI6WIN");

    val code: String get() = id
    val label: String get() = displayName

    companion object {
        fun fromId(raw: String?): ElfEngine? = when (raw?.trim()?.lowercase(Locale.ROOT)) {
            "ai6win", "ai6" -> AI6WIN
            "ai5win", "ai5" -> AI5WIN
            else -> null
        }
    }
}

data class ElfCatalogEntry(
    val id: String,
    val galGamesId: Int = 0,
    val titleZh: String,
    val titleJa: String,
    val titleEn: String = "",
    val year: Int,
    val engine: ElfEngine,
    val ai5GameId: String? = null,
    val width: Int = 800,
    val height: Int = 600,
    val coverResName: String = "",
    val summaryZh: String = "",
    val tags: List<String> = emptyList(),
    val matchKeywords: List<String> = emptyList(),
    val accentColor: Int = 0xFF3F51B5.toInt(),
    val supports3dMap: Boolean = (id == "biniku" || id == "biniku_gaiden")
) {
    val dirHints: List<String> get() = matchKeywords
}

/**
 * Lightweight single-`readdir()` directory snapshot (`dir.list()`) that avoids
 * calling `stat()` (`isFile()` / `isDirectory()`) on bulk media files such as
 * 30,000+ loose `.ogg` voice files in YU-NO.
 */
class DirSnapshot private constructor(
    val dir: File,
    val allNames: Array<String>,
    val lowerToActual: Map<String, String>,
    private val potentialSubdirNames: List<String>
) {
    val namesLower: Set<String> get() = lowerToActual.keys
    val isEmpty: Boolean get() = allNames.isEmpty()

    private var fileCache: HashMap<String, Boolean>? = null
    private var dirCache: HashMap<String, Boolean>? = null

    fun isRegularFile(actualName: String): Boolean {
        val cache = fileCache ?: HashMap<String, Boolean>().also { fileCache = it }
        return cache.getOrPut(actualName) { File(dir, actualName).isFile }
    }

    fun isSubdirectory(actualName: String): Boolean {
        val cache = dirCache ?: HashMap<String, Boolean>().also { dirCache = it }
        return cache.getOrPut(actualName) { File(dir, actualName).isDirectory }
    }

    fun existingFile(lowerName: String): File? {
        val actual = lowerToActual[lowerName] ?: return null
        return if (isRegularFile(actual)) File(dir, actual) else null
    }

    fun hasFile(lowerName: String): Boolean {
        val actual = lowerToActual[lowerName] ?: return false
        return isRegularFile(actual)
    }

    fun filesMatching(predicate: (lowerName: String) -> Boolean): List<File> {
        var out: ArrayList<File>? = null
        for ((lower, actual) in lowerToActual) {
            if (predicate(lower) && isRegularFile(actual)) {
                if (out == null) out = ArrayList()
                out.add(File(dir, actual))
            }
        }
        return out ?: emptyList()
    }

    fun anyFileMatching(predicate: (lowerName: String) -> Boolean): Boolean {
        for ((lower, actual) in lowerToActual) {
            if (predicate(lower) && isRegularFile(actual)) return true
        }
        return false
    }

    fun subdirsMatching(namePredicate: (lowerName: String) -> Boolean): List<File> {
        if (potentialSubdirNames.isEmpty()) return emptyList()
        var out: ArrayList<File>? = null
        for (name in potentialSubdirNames) {
            val lower = name.lowercase(Locale.ROOT)
            if (namePredicate(lower) && isSubdirectory(name)) {
                if (out == null) out = ArrayList()
                out.add(File(dir, name))
            }
        }
        return out ?: emptyList()
    }

    val iniFiles: List<File> by lazy(LazyThreadSafetyMode.NONE) {
        filesMatching { it.endsWith(".ini") }
    }

    val arcFiles: List<File> by lazy(LazyThreadSafetyMode.NONE) {
        filesMatching { it.endsWith(".arc") }
    }

    val exeFiles: List<File> by lazy(LazyThreadSafetyMode.NONE) {
        filesMatching { it.endsWith(".exe") }
    }

    val candidateSubdirs: List<File> by lazy(LazyThreadSafetyMode.NONE) {
        if (potentialSubdirNames.isEmpty()) return@lazy emptyList()
        val out = ArrayList<File>(potentialSubdirNames.size)
        for (name in potentialSubdirNames) {
            if (isSubdirectory(name)) {
                out.add(File(dir, name))
            }
        }
        out
    }

    companion object {
        private const val MAX_SCAN_ITERATIONS = 131_072

        private val IGNORED_MEDIA_EXTENSIONS = setOf(
            "ogg", "wav", "mp3", "bmp", "png", "jpg", "jpeg", "gif", "webp",
            "flac", "mid", "midi", "m4a", "aac", "wma", "opus",
            "avi", "mpg", "mpeg", "wmv", "mp4", "mkv", "mov", "ogv", "ogm",
            "tga", "dds", "psd", "tif", "tiff", "ico", "cur"
        )

        private val KNOWN_FILE_EXTENSIONS = setOf(
            "ini", "cini", "exe", "arc", "mes", "bin", "dat", "dll",
            "ttf", "ttc", "otf", "tbl", "json", "cfg",
            "gpx", "gp8", "gcc", "awd", "awf", "vsd", "g24", "akb", "rmt",
            "cpk", "pak", "lib", "bat", "cmd", "txt", "md", "url", "log",
            "sav", "tmp", "bak", "html", "htm", "pdf", "rtf", "chm", "hlp",
            "inf", "reg", "lnk", "msi", "cab", "ocx", "sys"
        )

        private fun extensionLower(name: String, dot: Int): String {
            val start = dot + 1
            val len = name.length - start
            if (len <= 0 || len > 16) return ""
            var needsLower = false
            for (i in start until name.length) {
                val c = name[i]
                if (c in 'A'..'Z' || c.code >= 128) {
                    needsLower = true
                    break
                }
            }
            val raw = name.substring(start)
            return if (needsLower) raw.lowercase(Locale.ROOT) else raw
        }

        fun capture(dir: File, maxNonMediaEntries: Int = Int.MAX_VALUE): DirSnapshot? {
            val names = dir.list() ?: return null
            if (names.isEmpty()) {
                return DirSnapshot(dir, names, emptyMap(), emptyList())
            }
            val lowerMap = HashMap<String, String>()
            val potentialSubdirs = ArrayList<String>()
            var nonMediaCount = 0
            val iterLimit = minOf(names.size, MAX_SCAN_ITERATIONS)
            for (i in 0 until iterLimit) {
                val name = names[i]
                if (name.isEmpty()) continue
                val dot = name.lastIndexOf('.')
                if (dot > 0 && dot < name.length - 1) {
                    val ext = extensionLower(name, dot)
                    if (ext in IGNORED_MEDIA_EXTENSIONS) {
                        continue
                    }
                    if (nonMediaCount >= maxNonMediaEntries) break
                    nonMediaCount++
                    val lower = name.lowercase(Locale.ROOT)
                    lowerMap.putIfAbsent(lower, name)
                    if (ext !in KNOWN_FILE_EXTENSIONS && !name.startsWith(".")) {
                        potentialSubdirs.add(name)
                    }
                } else {
                    if (nonMediaCount >= maxNonMediaEntries) break
                    nonMediaCount++
                    val lower = name.lowercase(Locale.ROOT)
                    lowerMap.putIfAbsent(lower, name)
                    if (!name.startsWith(".")) {
                        potentialSubdirs.add(name)
                    }
                }
            }
            return DirSnapshot(dir, names, lowerMap, potentialSubdirs)
        }
    }
}

object GameCatalog {
    const val GITHUB_URL = "https://github.com/TomorrowX6/ElfHub"

    /**
     * Complete 44-game Elf (エルフ) Windows catalog sourced from gal.games (organization=72),
     * classified across AI6WIN (17 titles, 2003-2015) and AI5WIN (27 titles, 1991-2002).
     */
    val entries: List<ElfCatalogEntry> = listOf(
        // =========================================================================
        // AI6WIN Titles (17 games, 2003–2015)
        // =========================================================================
        ElfCatalogEntry(
            id = "biniku",
            galGamesId = 11577,
            titleZh = "媚肉之香",
            titleJa = "媚肉の香り～ネトリネトラレヤリヤラレ～",
            year = 2008,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 800,
            height = 600,
            coverResName = "cover_biniku",
            summaryZh = "大学生拓也为筹集与女友由纪的毕业旅行资金，受雇成为三泽家独生女乙叶的住家家庭教师，由此卷入宅邸中压抑扭曲的欲望与情感漩涡。",
            tags = listOf("NTR", "家庭教师", "洋馆", "多结局", "汉化"),
            matchKeywords = listOf(
                "biniku no kaori",
                "binikunokaori",
                "biniku",
                "meirou zhi xiang",
                "媚肉の香り～ネトリネトラレヤリヤラレ～",
                "ネトリネトラレヤリヤラレ",
                "ネトリネトラレ",
                "媚肉の香り",
                "媚肉之香"
            ),
            accentColor = 0xFF26559B.toInt()
        ),
        ElfCatalogEntry(
            id = "biniku_gaiden",
            galGamesId = 14201,
            titleZh = "媚肉之香 番外篇：律子之叹，由纪之香",
            titleJa = "媚肉の香り 番外編「律子の溜息・由紀の香り」",
            year = 2008,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 800,
            height = 600,
            coverResName = "cover_biniku_gaiden",
            summaryZh = "《媚肉之香》官方番外篇，收录聚焦律子深夜密会的《律子之叹》与描绘由纪纯爱未来的《由纪之香》两部短篇剧本。",
            tags = listOf("番外篇", "FD", "人妻", "多结局", "汉化"),
            matchKeywords = listOf(
                "biniku no kaori bangai",
                "biniku_gaiden",
                "biniku gaiden",
                "biniku bangai",
                "biniku fd",
                "biniku_fd",
                "ritsuko no tameiki",
                "yuki no kaori",
                "媚肉の香り 番外編",
                "媚肉の香り番外編",
                "媚肉の香りfd",
                "媚肉の香り fd",
                "律子の溜息",
                "由紀の香り",
                "媚肉之香番外篇",
                "媚肉之香 番外篇",
                "媚肉之香 番外编",
                "媚肉之香 番外",
                "媚肉之香番外",
                "媚肉之香fd",
                "媚肉之香 fd",
                "媚肉之香外传",
                "媚肉番外",
                "媚肉番外篇",
                "律子之叹",
                "由纪之香",
                "ネイキッド"
            ),
            accentColor = 0xFFBF674B.toInt()
        ),
        ElfCatalogEntry(
            id = "gatenkei",
            galGamesId = 13040,
            titleZh = "民工女友",
            titleJa = "ボクの彼女はガテン系/彼女がした事、僕がされた事/巨乳妻完全捕獲計画/ボクの妻がアイツに寝取られました。",
            year = 2011,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 800,
            height = 600,
            coverResName = "cover_gatenkei",
            summaryZh = "建筑师田中雅史与昔日在工地相识的妻子美咲结婚三年后，随建设公司常务会田刚前往温泉旅行，逐渐察觉夫妻关系背后暗藏的背叛与裂痕。",
            tags = listOf("NTR", "人妻", "现代剧情", "多结局", "汉化"),
            matchKeywords = listOf(
                "boku no kanojo wa gatenkei",
                "bokunokanojowagatenkei",
                "gatenkei",
                "ボクの彼女はガテン系",
                "彼女がした事、僕がされた事",
                "ボクの妻がアイツに寝取られました",
                "巨乳妻完全捕獲計画",
                "民工女友",
                "我的民工女友",
                "我的女友是蓝领",
                "我老婆被那家伙睡了"
            ),
            accentColor = 0xFFC45F57.toInt()
        ),
        ElfCatalogEntry(
            id = "maro1",
            galGamesId = 4904,
            titleZh = "麻吕的患者是蓝领",
            titleJa = "麻呂の患者はガテン系",
            year = 2013,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 1024,
            height = 768,
            coverResName = "cover_maro1",
            summaryZh = "怪医柿之股彦麻吕在诊所中接诊前来求医的绫濑咲美，在赢得她的信赖并介入其婚姻烦恼的过程中，掀开了系列三部曲的序幕。",
            tags = listOf("NTR", "人妻", "医生", "三部曲", "蓝领系列"),
            matchKeywords = listOf(
                "maro no kanja wa gatenkei",
                "maronokanjawagatenkei",
                "maro1",
                "麻呂の患者はガテン系",
                "麻吕的患者是蓝领"
            ),
            accentColor = 0xFFAA2744.toInt()
        ),
        ElfCatalogEntry(
            id = "maro2",
            galGamesId = 5018,
            titleZh = "麻吕的患者是蓝领2",
            titleJa = "麻呂の患者はガテン系2",
            year = 2013,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 1024,
            height = 768,
            coverResName = "cover_maro2",
            summaryZh = "面对丈夫雅史日益扭曲的癖好，因爱隐忍的咲美濒临极限；45岁的暗医彦麻吕护妻心切再度出手，卷入更加失控的修罗场。",
            tags = listOf("NTR", "人妻", "医生", "三部曲", "续作"),
            matchKeywords = listOf(
                "maro no kanja wa gatenkei 2",
                "maro no kanja wa gatenkei2",
                "maro2",
                "麻呂の患者はガテン系2",
                "麻呂の患者はガテン系 2",
                "麻吕的患者是蓝领2",
                "麻吕的患者是蓝领 2"
            ),
            accentColor = 0xFFC0874D.toInt()
        ),
        ElfCatalogEntry(
            id = "maro3",
            galGamesId = 5356,
            titleZh = "麻吕的患者是蓝领3 完结篇",
            titleJa = "麻呂の患者はガテン系3 完結編",
            year = 2015,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 1024,
            height = 768,
            coverResName = "cover_maro3",
            summaryZh = "Elf社最后一部正统长篇大作。咲美与雅史的死结仍未解开，本应搬离的横川与神秘幽灵少女接连现身，彦麻吕的物语迎来最终完结。",
            tags = listOf("人妻", "医生", "三部曲", "完结篇", "Elf绝唱"),
            matchKeywords = listOf(
                "maro no kanja wa gatenkei 3",
                "maro no kanja wa gatenkei3",
                "maro3",
                "麻呂の患者はガテン系3",
                "麻呂の患者はガテン系 3",
                "麻呂の患者はガテン系3 完結編",
                "麻吕的患者是蓝领3",
                "麻吕的患者是蓝领 3"
            ),
            accentColor = 0xFFC48F58.toInt()
        ),
        ElfCatalogEntry(
            id = "ningen_debris",
            galGamesId = 12072,
            titleZh = "人间残渣",
            titleJa = "人間デブリ～コンナジブンニダレガシタ？～",
            year = 2010,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 800,
            height = 600,
            coverResName = "cover_ningen_debris",
            summaryZh = "在没有灯光的漆黑房间里，洗手间的水声回荡不止。围绕女主角与恋人、未婚夫及姐姐之间的扭曲羁绊，展开压抑而残酷的心理崩坏剧。",
            tags = listOf("暗黑", "NTR", "心理崩坏", "多结局", "汉化"),
            matchKeywords = listOf(
                "ningen debris",
                "ningendebris",
                "renjian canzha",
                "人間デブリ",
                "コンナジブンニダレガシタ",
                "人间残渣"
            ),
            accentColor = 0xFFC48858.toInt()
        ),
        ElfCatalogEntry(
            id = "kawarazakike2",
            galGamesId = 14582,
            titleZh = "河原崎家一族2 完全版",
            titleJa = "河原崎家の一族 2 完全版",
            year = 2003,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 640,
            height = 480,
            coverResName = "cover_kawarazakike2",
            summaryZh = "优马陪伴恋人三条杏奈造访深山古宅河原崎家参加当家64岁寿宴，却发现宅邸暗流涌动，想要带她逃离却屡屡受阻于重重漆黑阴谋。",
            tags = listOf("悬疑", "洋馆", "NTR", "暗黑", "汉化"),
            matchKeywords = listOf(
                "kawarazakike no ichizoku 2",
                "kawarazaki-ke no ichizoku 2",
                "kawarazakike2",
                "kawa2",
                "heyuanqijiayizu 2",
                "河原崎家の一族2",
                "河原崎家一族2",
                "河原崎家的一族2"
            ),
            accentColor = 0xFF8F3241.toInt()
        ),
        ElfCatalogEntry(
            id = "kakyuusei2",
            galGamesId = 13172,
            titleZh = "下级生2",
            titleJa = "下級生2",
            year = 2004,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "kakyuusei2",
            width = 640,
            height = 480,
            coverResName = "cover_kakyuusei2",
            summaryZh = "主人公织屋浪马在一年校园时光里，通过时间与金钱日程管理，与柴门环等十余位性格各异的女主角展开深入交流与纯爱恋爱物语。",
            tags = listOf("恋爱模拟", "校园", "日程管理", "纯爱", "汉化"),
            matchKeywords = listOf(
                "kakyuusei 2",
                "kakyuusei2",
                "kakyusei 2",
                "kakyusei2",
                "underclassmates 2",
                "下級生2",
                "下級生 2",
                "下级生2",
                "下级生 2"
            ),
            accentColor = 0xFFA73B48.toInt()
        ),
        ElfCatalogEntry(
            id = "hanatohebi",
            galGamesId = 8055,
            titleZh = "花与蛇",
            titleJa = "花と蛇",
            year = 2005,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "hanatohebi",
            width = 640,
            height = 480,
            coverResName = "cover_hanatohebi",
            summaryZh = "改编自团鬼六经典官能小说。大富豪远山隆义的专属司机川田，在继女绑架勒索风波中护送绝世美貌的夫人静子赴约，就此坠入禁忌深渊。",
            tags = listOf("官能悬疑", "人妻", "SM", "昭和背景", "名著改编"),
            matchKeywords = listOf(
                "hana to hebi",
                "hanatohebi",
                "花と蛇",
                "花与蛇",
                "花與蛇"
            ),
            accentColor = 0xFF8F3C32.toInt()
        ),
        ElfCatalogEntry(
            id = "otto_no_mae",
            galGamesId = 7496,
            titleZh = "在丈夫面前被侵犯…",
            titleJa = "夫の前で犯されて・・・",
            year = 2006,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 800,
            height = 600,
            coverResName = "cover_otto_no_mae",
            summaryZh = "心理咨询师刑部圭吾在表面正规、暗地榨取女患者的杉之森诊所任职，某日发现曾暗恋的女性竟成了前上司的妻子并前来就诊，复仇与欲望随之爆发。",
            tags = listOf("NTR", "人妻", "诊所", "复仇", "YellowPig"),
            matchKeywords = listOf(
                "otto no mae de okasarete",
                "ottonomaedeokasarete",
                "otto_no_mae",
                "violated in front of the husband",
                "夫の前で犯されて",
                "夫の前で●されて",
                "在丈夫面前被侵犯",
                "若妻万華鏡"
            ),
            accentColor = 0xFF934733.toInt()
        ),
        ElfCatalogEntry(
            id = "raimuiro_ryuukitan_x",
            galGamesId = 7427,
            titleZh = "らいむいろ流奇譚Ⅹ ～恋、教ヘテクダサイ。～",
            titleJa = "らいむいろ流奇譚Ⅹ ～恋、教ヘテクダサイ。～",
            year = 2004,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "raimuiro_ryuukitan_x",
            width = 640,
            height = 480,
            coverResName = "cover_raimuiro_ryuukitan_x",
            summaryZh = "明治浪漫战记《礼武战奇谭》正统续篇，以新任教官犬养强志郎与天乃原学级五位礼武少女的成长羁绊为核心，兼具战棋战斗与恋爱剧情。",
            tags = listOf("SLG", "明治浪漫", "礼武系列", "美少女", "续作"),
            matchKeywords = listOf(
                "raimuiro ryuukitan x",
                "lime iro ryuukitan x",
                "ryuukitan",
                "らいむいろ流奇譚x",
                "らいむいろ流奇譚Ⅹ",
                "らいむいろ流奇譚",
                "恋、教ヘテクダサイ",
                "天乃原学級日誌"
            ),
            accentColor = 0xFF589BC4.toInt()
        ),
        ElfCatalogEntry(
            id = "raimuiro_jankitan",
            galGamesId = 7421,
            titleZh = "らいむいろ雀奇譚 ～明治日本、乙女先ヅモス。～",
            titleJa = "らいむいろ雀奇譚 ～明治日本、乙女先ヅモス。～",
            year = 2003,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 640,
            height = 480,
            coverResName = "cover_raimuiro_jankitan",
            summaryZh = "《らいむいろ戦奇譚》人气角色全员登场的明治风麻将衍生外传，在轻松热闹的牌桌对局中解锁专属剧情与特典互动。",
            tags = listOf("麻将", "礼武系列", "明治浪漫", "外传"),
            matchKeywords = listOf(
                "raimuiro jankitan",
                "lime iro jankitan",
                "jankitan",
                "らいむいろ雀奇譚",
                "乙女先ヅモス"
            ),
            accentColor = 0xFFC48C57.toInt()
        ),
        ElfCatalogEntry(
            id = "datsuijan3",
            galGamesId = 2558,
            titleZh = "エルフオールスターズ脱衣雀3",
            titleJa = "エルフオールスターズ脱衣雀3",
            year = 2006,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "datsuijan3",
            width = 800,
            height = 600,
            coverResName = "cover_datsuijan3",
            summaryZh = "Elf全明星脱衣麻将系列第三弹，集结39位历代人气女主角，收录逾150段全动画脱衣演出与换装Cosplay奖励模式。",
            tags = listOf("脱衣麻将", "全明星", "全动画", "Cosplay"),
            matchKeywords = listOf(
                "elf all stars datsuijan 3",
                "elf all stars 脱衣雀3",
                "elf allstar's 脱衣雀3",
                "datsuijan 3",
                "datsuijan3",
                "datsui jan 3",
                "datsui-jan-3",
                "datuijan 3",
                "datuijan3",
                "エルフオールスターズ脱衣雀3",
                "エルフオールスターズ脱衣雀 3",
                "脱衣雀3",
                "脱衣雀 3",
                "脱衣麻将3",
                "脱衣麻将 3",
                "脱衣麻雀3",
                "脱衣麻雀 3"
            ),
            accentColor = 0xFFBC8042.toInt()
        ),
        ElfCatalogEntry(
            id = "elf_wonderland",
            galGamesId = 4352,
            titleZh = "エルフ イン ワンダーランド",
            titleJa = "エルフ イン ワンダーランド",
            year = 2011,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 800,
            height = 500,
            coverResName = "cover_elf_wonderland",
            summaryZh = "汇聚多款Elf经典名作角色的复古怀旧指令输入式文字冒险游戏，致敬80年代PC冒险游戏的独特游玩体验。",
            tags = listOf("全明星", "复古AVG", "指令输入", "合集"),
            matchKeywords = listOf(
                "elf in wonderland",
                "élf in wonderland",
                "elf_wonderland",
                "エルフ イン ワンダーランド",
                "エルフインワンダーランド"
            ),
            accentColor = 0xFF153BD9.toInt()
        ),
        ElfCatalogEntry(
            id = "elf_wonderland2",
            galGamesId = 4673,
            titleZh = "エルフ イン ワンダーランド２",
            titleJa = "エルフ イン ワンダーランド２",
            year = 2012,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 800,
            height = 600,
            coverResName = "cover_elf_wonderland2",
            summaryZh = "《Elf in Wonderland》续篇，延续经典片假名指令输入式复古冒险玩法，集结更多Elf人气角色展开跨作联动冒险。",
            tags = listOf("全明星", "复古AVG", "指令输入", "续作"),
            matchKeywords = listOf(
                "elf in wonderland 2",
                "élf in wonderland 2",
                "elf_wonderland2",
                "エルフ イン ワンダーランド2",
                "エルフ イン ワンダーランド 2",
                "エルフインワンダーランド2"
            ),
            accentColor = 0xFF111BB0.toInt()
        ),

        // =========================================================================
        // AI5WIN / AIWIN Titles (27 games, 1991–2002)
        // =========================================================================
        ElfCatalogEntry(
            id = "yuno",
            galGamesId = 16638,
            titleZh = "在世界尽头咏唱恋曲的少女YU-NO",
            titleJa = "この世の果てで恋を唄う少女YU-NO",
            year = 1996,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "yuno",
            width = 640,
            height = 400,
            coverResName = "cover_yuno",
            summaryZh = "菅野洋之巅峰神作。少年有马拓也收到失踪历史学家父亲寄来的宝玉与并行世界装置，借由A.D.M.S系统穿梭无数时间线追寻世界尽头的真相。",
            tags = listOf("科幻", "平行世界", "悬疑", "殿堂神作", "汉化"),
            matchKeywords = listOf(
                "kono yo no hate de koi o utau shoujo yu-no",
                "yu-no - the girl that chants love at the edge of the world",
                "～この世の果てで恋を唄う少女～",
                "この世の果てで恋を唄う少女yu-no",
                "この世の果てで恋を唄う少女",
                "在世界尽头咏唱恋曲的少女yu-no",
                "在世界尽头咏唱恋曲的少女",
                "在世界尽头歌唱恋曲的少女",
                "koihate",
                "yu-no",
                "yuno"
            ),
            accentColor = 0xFFC78C56.toInt()
        ),
        ElfCatalogEntry(
            id = "doukyuusei",
            galGamesId = 13174,
            titleZh = "同级生 (Windows原版 / Remake)",
            titleJa = "同級生",
            year = 1999,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "doukyuusei",
            width = 640,
            height = 480,
            coverResName = "cover_doukyuusei",
            summaryZh = "开创恋爱模拟游戏先河的里程碑之作。主角在学生时代最后的暑假打工攒钱并穿梭小镇与众多女孩邂逅。AI5WIN兼容Windows原版与Original版。",
            tags = listOf("恋爱模拟", "地图探索", "经典鼻祖", "纯爱", "汉化"),
            matchKeywords = listOf(
                "doukyuusei",
                "doukyusei",
                "classmates",
                "nanpa 1",
                "同級生オリジナル版",
                "同級生 windows版",
                "同級生",
                "同级生1original",
                "同级生original",
                "同级生"
            ),
            accentColor = 0xFFB74050.toInt()
        ),
        ElfCatalogEntry(
            id = "doukyuusei2",
            galGamesId = 16639,
            titleZh = "同级生2",
            titleJa = "同級生2",
            year = 1995,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "doukyuusei2",
            width = 640,
            height = 400,
            coverResName = "cover_doukyuusei2",
            summaryZh = "以寒冬两周为舞台的《同级生》经典正统续作。戏剧性与人物刻画大幅强化，在15位各具魅力的女主角间交织出令人难忘的青春恋曲。",
            tags = listOf("恋爱模拟", "地图探索", "冬日青春", "经典名作", "汉化"),
            matchKeywords = listOf(
                "doukyuusei 2",
                "doukyuusei2",
                "doukyusei 2",
                "doukyusei2",
                "classmates 2",
                "nanpa 2",
                "同級生2",
                "同級生 2",
                "同級生2リメイク",
                "同级生2",
                "同级生 2"
            ),
            accentColor = 0xFFB3503F.toInt()
        ),
        ElfCatalogEntry(
            id = "kakyuusei",
            galGamesId = 16641,
            titleZh = "下级生",
            titleJa = "下級生",
            year = 1996,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "kakyuusei",
            width = 640,
            height = 400,
            coverResName = "cover_kakyuusei",
            summaryZh = "继承《同级生》地图移动系统的四季长篇恋爱冒险。主人公健太郎在一整年的校园生活中，与结城瑞穗等女主角随季节流转逐渐培育深厚感情。",
            tags = listOf("恋爱模拟", "校园", "四季事件", "经典名作", "汉化"),
            matchKeywords = listOf(
                "kakyuusei",
                "kakyusei",
                "underclassmates",
                "hageupsaeng",
                "下級生 -オリジナル復刻版-",
                "下級生",
                "下级生1",
                "下级生"
            ),
            accentColor = 0xFFBB5841.toInt()
        ),
        ElfCatalogEntry(
            id = "isaku",
            galGamesId = 14202,
            titleZh = "遗作",
            titleJa = "遺作",
            year = 1995,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "isaku",
            width = 640,
            height = 480,
            coverResName = "cover_isaku",
            summaryZh = "暑假某日，小暮健太与数名师生被神秘书信引至即将拆除的旧校舍并遭反锁，必须在变态校工伊头遗作的暗影下寻找生路并揭开一年前命案真相。",
            tags = listOf("密室逃脱", "悬疑惊悚", "伊头三部曲", "经典名作", "汉化"),
            matchKeywords = listOf(
                "isaku98",
                "isaku",
                "遺作 リニューアル",
                "遺作98",
                "遺作",
                "遗作"
            ),
            accentColor = 0xFFC25363.toInt()
        ),
        ElfCatalogEntry(
            id = "shuusaku",
            galGamesId = 11505,
            titleZh = "臭作",
            titleJa = "臭作",
            year = 1998,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "shuusaku",
            width = 640,
            height = 480,
            coverResName = "cover_shuusaku",
            summaryZh = "伊头家次男臭作潜入集世音乐院女子宿舍担任管理员，利用偷窥与收集弱点步步逼近才华横溢的少女们。本作首次由玩家直接扮演反派视角。",
            tags = listOf("反派主角", "悬疑潜行", "伊头三部曲", "经典名作", "汉化"),
            matchKeywords = listOf(
                "shuusaku",
                "syuusaku",
                "shusaku",
                "しゅうさく",
                "臭作"
            ),
            accentColor = 0xFFCD364E.toInt()
        ),
        ElfCatalogEntry(
            id = "kisaku",
            galGamesId = 14686,
            titleZh = "鬼作",
            titleJa = "鬼作",
            year = 2001,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "kisaku",
            width = 640,
            height = 480,
            coverResName = "cover_kisaku",
            summaryZh = "得知次兄臭作死讯的伊头家末弟鬼作，应聘成为杉本制药员工宿舍的临时管理员，在压抑与疯狂中拉开伊头家三部曲收官之作的序幕。",
            tags = listOf("反派主角", "暗黑", "伊头三部曲", "多结局", "汉化"),
            matchKeywords = listOf(
                "kisaku-anim",
                "kisaku",
                "鬼作アニメーション追加完全版",
                "鬼作 完全版",
                "鬼作"
            ),
            accentColor = 0xFFA08836.toInt()
        ),
        ElfCatalogEntry(
            id = "aishimai",
            galGamesId = 16679,
            titleZh = "爱姐妹～二人的果实～",
            titleJa = "愛姉妹 ～二人の果実～",
            year = 1994,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "aishimai",
            width = 640,
            height = 480,
            coverResName = "cover_aishimai",
            summaryZh = "Silky's与Elf联手推出的经典暗黑伦理名作。丈人以幸绘引发的事故为要挟，逐步侵蚀她与女儿智子、留美的生活，陷入无法回头的欲望深渊。",
            tags = listOf("暗黑", "姐妹", "凌辱", "Silky's名作"),
            matchKeywords = listOf(
                "aishimai",
                "ai shimai",
                "immoral sisters",
                "愛姉妹 ～二人の果実～",
                "愛姉妹",
                "爱姐妹～二人的果实～",
                "爱姐妹"
            ),
            accentColor = 0xFFC72636.toInt()
        ),
        ElfCatalogEntry(
            id = "kawarazakike",
            galGamesId = 17081,
            titleZh = "河原崎家的一族",
            titleJa = "河原崎家の一族",
            year = 1993,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "kawarazakike",
            width = 640,
            height = 480,
            coverResName = "cover_kawarazakike",
            summaryZh = "受高额报酬吸引，大学生六郎在暑假前往古老洋馆河原崎家帮佣，却发现宅邸中的女主人、千金与女仆们皆笼罩在异样而诡秘的氛围之中。",
            tags = listOf("洋馆", "悬疑", "暗黑", "女仆", "经典名作"),
            matchKeywords = listOf(
                "kawarazakike no ichizoku",
                "kawarazaki-ke no ichizoku",
                "kawarazakike",
                "河原崎家の一族",
                "河原崎家的一族",
                "河原崎家一族"
            ),
            accentColor = 0xFFA56C3A.toInt()
        ),
        ElfCatalogEntry(
            id = "nonomura",
            galGamesId = 10550,
            titleZh = "野野村病院的人们",
            titleJa = "野々村病院の人々",
            year = 1994,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "nonomura",
            width = 640,
            height = 480,
            coverResName = "cover_nonomura",
            summaryZh = "怪才侦探海原琢磨吕因骨折住进黑幕频传的野野村病院，接受院长遗孀亚希子委托暗中调查院长离奇身亡的真相，逐步揭开医院背后的重重秘密。",
            tags = listOf("侦探推理", "悬疑", "病院", "经典名作"),
            matchKeywords = listOf(
                "nonomura byouin no hitobito",
                "the mystery of nonomura hospital",
                "nonomura",
                "野々村病院の人々",
                "野野村病院的人们"
            ),
            accentColor = 0xFF346096.toInt()
        ),
        ElfCatalogEntry(
            id = "beyond",
            galGamesId = 17048,
            titleZh = "ビ・ ヨンド ～黒大将に見られてる～",
            titleJa = "ビ・ ヨンド ～黒大将に見られてる～",
            year = 1996,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "beyond",
            width = 640,
            height = 480,
            coverResName = "cover_beyond",
            summaryZh = "失忆醒来却莫名成了“魔王”的主人公，带着自称侍从的少女漂泊宇宙，渴望平静生活却屡屡与各路少女卷入令人捧腹的脱线太空闹剧。",
            tags = listOf("科幻喜剧", "宇宙冒险", "RPG/AVG", "Silky's"),
            matchKeywords = listOf(
                "be-yond",
                "beyond",
                "kurodaishou ni mirareteru",
                "ビ・ヨンド",
                "ビ・ ヨンド",
                "ビ·ヨンド",
                "黒大将に見られてる"
            ),
            accentColor = 0xFFAD192A.toInt()
        ),
        ElfCatalogEntry(
            id = "shangrlia",
            galGamesId = 10008,
            titleZh = "エルフ大人の缶詰 (SHANGRLIA)",
            titleJa = "SHANGRLIA",
            year = 1991,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "shangrlia",
            width = 640,
            height = 400,
            coverResName = "cover_shangrlia",
            summaryZh = "收录于《エルフ大人の缶詰 (elf Classics)》的经典奇幻战棋SRPG。现代青年因缘际会卷入魔法异界王国战争，率领十位女性将官击退侵略军。",
            tags = listOf("SRPG", "异世界", "战棋", "ElfClassics"),
            matchKeywords = listOf(
                "shangrlia2",
                "shangrlia",
                "elf classics",
                "シャングリラ",
                "ｼｬﾝｸﾞﾘﾗ",
                "エルフ大人の缶詰"
            ),
            accentColor = 0xFFC25340.toInt()
        ),
        ElfCatalogEntry(
            id = "koihime",
            galGamesId = 16760,
            titleZh = "恋姬",
            titleJa = "恋姫",
            year = 1995,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "koihime",
            width = 640,
            height = 480,
            coverResName = "cover_koihime",
            summaryZh = "离乡十五年重返祖母故居的大学生武藏，在宁静山村中与四位儿时曾定下婚约却被自己遗忘的少女重逢，一段温柔神秘的乡间恋语就此展开。",
            tags = listOf("恋爱冒险", "青梅竹马", "巫女", "乡村奇谭"),
            matchKeywords = listOf(
                "koihime",
                "k・o・i・h・i・m・e",
                "mystic princess",
                "恋姫",
                "恋姬"
            ),
            accentColor = 0xFFC48858.toInt()
        ),
        ElfCatalogEntry(
            id = "yukinojou",
            galGamesId = 11194,
            titleZh = "明日的雪之丞",
            titleJa = "あしたの雪之丞",
            year = 2001,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "yukinojou",
            width = 640,
            height = 480,
            coverResName = "cover_yukinojou",
            summaryZh = "背负过去心伤转学至鹿岛学园的拳击少年雪村雪之丞，在结识豪爽同班少女春日芹奈与众多伙伴后，渐渐敞开心扉重拾炽热青春。",
            tags = listOf("校园", "拳击热血", "青春恋爱", "治愈", "汉化"),
            matchKeywords = listOf(
                "ashita no yukinojou",
                "tomorrow's yukinojou",
                "yukinojou",
                "あしたの雪之丞",
                "明日的雪之丞"
            ),
            accentColor = 0xFFBF485F.toInt()
        ),
        ElfCatalogEntry(
            id = "yukinojou2",
            galGamesId = 1437,
            titleZh = "胜 明日的雪之丞2",
            titleJa = "勝　あしたの雪之丞２",
            year = 2002,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "yukinojou2",
            width = 640,
            height = 480,
            coverResName = "cover_yukinojou2",
            summaryZh = "前作雪之丞的挚友兼劲敌“胜”自重伤昏迷苏醒后被迫告别拳台，在私立凉月学园的新日常中直面迷茫与遗憾，寻找属于自己的最终了断。",
            tags = listOf("校园", "拳击热血", "青春成长", "续作"),
            matchKeywords = listOf(
                "masaru: ashita no yukinojou 2",
                "ashita no yukinojou 2",
                "ashitano yukinojou 2",
                "tomorrow's yukinojou 2",
                "yukinojou 2",
                "yukinojou2",
                "勝 あしたの雪之丞2",
                "勝　あしたの雪之丞2",
                "勝あしたの雪之丞2",
                "あしたの雪之丞2",
                "あしたの雪之丞 2",
                "胜 明日的雪之丞2",
                "胜明日的雪之丞2",
                "明日的雪之丞2",
                "明日的雪之丞 2"
            ),
            accentColor = 0xFFB03D57.toInt()
        ),
        ElfCatalogEntry(
            id = "datsuijan",
            galGamesId = 661,
            titleZh = "エルフオールスターズ脱衣雀",
            titleJa = "エルフオールスターズ脱衣雀",
            year = 2000,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "allstars",
            width = 640,
            height = 480,
            coverResName = "cover_datsuijan",
            summaryZh = "集结34位Elf经典作品女主角的正统四人脱衣麻将首作，配备双屏滚动演出与逾15000句语音，还可在商店收集壁纸与桌面配件。",
            tags = listOf("脱衣麻将", "全明星", "桌面特典"),
            matchKeywords = listOf(
                "elf allstar's 脱衣雀",
                "elf all stars datsuijan",
                "datsuijan",
                "datsui jan",
                "datsui-jan",
                "datuijan",
                "allstars",
                "エルフオールスターズ脱衣雀",
                "脱衣雀",
                "脱衣麻将",
                "脱衣麻雀"
            ),
            accentColor = 0xFFC15F4F.toInt()
        ),
        ElfCatalogEntry(
            id = "datsuijan2",
            galGamesId = 888,
            titleZh = "エルフオールスターズ脱衣雀2",
            titleJa = "エルフオールスターズ脱衣雀2",
            year = 2001,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "datsuijan2",
            width = 640,
            height = 480,
            coverResName = "cover_datsuijan2",
            summaryZh = "全明星脱衣麻将第二弹，对战阵容扩充至36位以上角色，搭载约100段全动画脱衣影片与25000句语音，诚意十足。",
            tags = listOf("脱衣麻将", "全明星", "全动画", "续作"),
            matchKeywords = listOf(
                "elf all stars datsuijan 2",
                "elf all stars 脱衣雀2",
                "elf allstar's 脱衣雀2",
                "datsuijan 2",
                "datsuijan2",
                "datsui jan 2",
                "datsui-jan-2",
                "datuijan 2",
                "datuijan2",
                "エルフオールスターズ脱衣雀2",
                "エルフオールスターズ脱衣雀 2",
                "脱衣雀2",
                "脱衣雀 2",
                "脱衣麻将2",
                "脱衣麻将 2",
                "脱衣麻雀2",
                "脱衣麻雀 2"
            ),
            accentColor = 0xFFBF4B5A.toInt()
        ),
        ElfCatalogEntry(
            id = "words_worth",
            galGamesId = 7802,
            titleZh = "光与影的传说",
            titleJa = "WORDS・WORTH",
            year = 1993,
            engine = ElfEngine.AI6WIN,
            ai5GameId = null,
            width = 640,
            height = 480,
            coverResName = "cover_words_worth",
            summaryZh = "分隔光影两界的石板破碎引发百年战争。影之一族王子阿斯特拉尔为获婚约者莎伦认可踏上磨炼剑技之旅，逐步揭开石板背后的世界真相。",
            tags = listOf("DRPG", "奇幻冒险", "剑与魔法", "经典名作"),
            matchKeywords = listOf(
                "words・worth",
                "words worth",
                "wordsworth",
                "ワーズ・ワース",
                "ワーズワース",
                "光与影的传说",
                "光與影的傳說"
            ),
            accentColor = 0xFFAB1628.toInt()
        ),
        ElfCatalogEntry(
            id = "words_worth_classic",
            galGamesId = 16839,
            titleZh = "Words Worth (经典原版)",
            titleJa = "Words Worth",
            year = 1993,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "words_worth",
            width = 640,
            height = 480,
            coverResName = "cover_words_worth_classic",
            summaryZh = "Elf社经典3D迷宫探索RPG《Words Worth》1999年Windows原版复刻条目，扮演影之族王子探寻破碎石板与光影百年战争之谜。",
            tags = listOf("DRPG", "奇幻冒险", "Windows复刻", "经典名作"),
            matchKeywords = listOf(
                "words worth classic",
                "words_worth_classic",
                "words worth 99",
                "words worth win95",
                "wordsworth win95",
                "wordsworth99",
                "ワーズ・ワース win95"
            ),
            accentColor = 0xFFAC152A.toInt()
        ),
        ElfCatalogEntry(
            id = "dragon_knight4",
            galGamesId = 13948,
            titleZh = "龙骑士4",
            titleJa = "ドラゴンナイト4",
            year = 1994,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "dragon_knight4",
            width = 800,
            height = 600,
            coverResName = "cover_dragon_knight4",
            summaryZh = "竹井正树名作《龙骑士》系列集大成之战棋SRPG。勇者武尊之子大和翔临危启程，在残酷战争与伙伴羁绊中成长并直面魔王军团。",
            tags = listOf("SRPG", "奇幻战棋", "龙骑士系列", "经典神作", "官方中文"),
            matchKeywords = listOf(
                "dragon knight 4",
                "dragon knight iv",
                "dragonknight4",
                "dragon_knight4",
                "dk4",
                "ドラゴンナイト4",
                "龙骑士4",
                "龍騎士4",
                "龍騎士iv"
            ),
            accentColor = 0xFFA54F39.toInt()
        ),
        ElfCatalogEntry(
            id = "refrain_blue",
            galGamesId = 7804,
            titleZh = "蓝色乐章",
            titleJa = "リフレインブルー",
            year = 1999,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "refrain_blue",
            width = 640,
            height = 480,
            coverResName = "cover_refrain_blue",
            summaryZh = "以盛夏碧海小镇为舞台的纯爱视觉小说。厌倦都市喧嚣的青年松永善行回到海滨度夏，与多位怀揣心事的少女邂逅，在潮声中谱写淡淡哀愁的夏日恋歌。",
            tags = listOf("纯爱", "夏日海滨", "视觉小说", "治愈催泪"),
            matchKeywords = listOf(
                "refrain blue",
                "refrainblue",
                "refrain_blue",
                "リフレインブルー",
                "蓝色乐章",
                "藍色樂章"
            ),
            accentColor = 0xFF134EAE.toInt()
        ),
        ElfCatalogEntry(
            id = "hyakki",
            galGamesId = 1276,
            titleZh = "百鬼 ～被淫默的废墟～",
            titleJa = "百鬼 ～淫黙された廃墟～",
            year = 2002,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "hyakki",
            width = 640,
            height = 480,
            coverResName = "cover_hyakki",
            summaryZh = "应友人邀约踏上废弃煤矿孤岛“应化岛”的主人公，本以为是一场寻常假期，却在寂静废墟中逐步触及尘封多年的猎奇伤痕与诡异秘密。",
            tags = listOf("孤岛悬疑", "废墟探索", "猎奇惊悚", "暗黑"),
            matchKeywords = listOf(
                "hyakki",
                "inmokuserareta haikyo",
                "百鬼 ～淫黙された廃墟～",
                "百鬼～淫黙された廃墟～",
                "百鬼 -淫黙された廃墟-",
                "百鬼 ～被淫默的废墟～",
                "百鬼"
            ),
            accentColor = 0xFFA1383D.toInt()
        ),
        ElfCatalogEntry(
            id = "raimuiro_senkitan",
            galGamesId = 8689,
            titleZh = "らいむいろ戦奇譚 ～明治日本、乙女防人ス。～",
            titleJa = "らいむいろ戦奇譚 ～明治日本、乙女防人ス。～",
            year = 2002,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "raimuiro_senkitan",
            width = 640,
            height = 480,
            coverResName = "cover_raimuiro_senkitan",
            summaryZh = "明治38年，日俄战局吃紧。赤堀悟原作企划的战场浪漫SLG，五位身怀终极兵器“礼武”之力的少女齐聚战舰天乃原，为守护祖国并肩作战。",
            tags = listOf("SLG", "明治浪漫", "礼武系列", "美少女"),
            matchKeywords = listOf(
                "raimuiro senkitan",
                "lime iro senkitan",
                "senkitan",
                "らいむいろ戦奇譚",
                "乙女防人ス",
                "礼武战奇谭"
            ),
            accentColor = 0xFF408BDC.toInt()
        ),
        ElfCatalogEntry(
            id = "elle",
            galGamesId = 7329,
            titleZh = "ELLE",
            titleJa = "ELLE",
            year = 1991,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "elle",
            width = 640,
            height = 400,
            coverResName = "cover_elle",
            summaryZh = "2030年核战后的近未来穹顶都市。作为顶级SS级狙击手的主人公奉命协助女狙击手艾尔·迈尔斯，对抗企图破坏地球复兴计划的秘密组织。",
            tags = listOf("赛博科幻", "末世", "狙击特工", "早期经典"),
            matchKeywords = listOf(
                "elle",
                "〔el〕",
                "el（エル）",
                "エル elle",
                "l - elle"
            ),
            accentColor = 0xFFB67840.toInt()
        ),
        ElfCatalogEntry(
            id = "tousaku",
            galGamesId = 13173,
            titleZh = "盗作",
            titleJa = "盗作",
            year = 1995,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "tousaku",
            width = 640,
            height = 480,
            coverResName = "cover_tousaku",
            summaryZh = "收录于《遗作》系列的官方恶搞番外短篇，以荒诞喜剧笔触戏仿本篇角色与桥段，收录多条令人忍俊不禁的搞怪结局。",
            tags = listOf("恶搞喜剧", "FD", "伊头系列", "短篇", "汉化"),
            matchKeywords = listOf(
                "tousaku",
                "tosaku",
                "盗作"
            ),
            accentColor = 0xFF8F3C32.toInt()
        ),
        ElfCatalogEntry(
            id = "doushuusei",
            galGamesId = 16640,
            titleZh = "同臭生",
            titleJa = "同臭生",
            year = 1999,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "doushuusei",
            width = 640,
            height = 480,
            coverResName = "cover_doushuusei",
            summaryZh = "Elf官方粉丝俱乐部特典恶搞短篇，将《同级生》的校园恋爱舞台与《臭作》的重口反派角色荒诞混搭，笑料与冲击力十足。",
            tags = listOf("恶搞", "FD", "联动", "短篇", "汉化"),
            matchKeywords = listOf(
                "doushuusei",
                "doshusei",
                "同臭生"
            ),
            accentColor = 0xFFAD4D3C.toInt()
        ),
        ElfCatalogEntry(
            id = "hagesaku",
            galGamesId = 9831,
            titleZh = "秃作",
            titleJa = "禿作",
            year = 2001,
            engine = ElfEngine.AI5WIN,
            ai5GameId = "hagesaku",
            width = 640,
            height = 480,
            coverResName = "cover_hagesaku",
            summaryZh = "《鬼作》时期的Elf公式番外恶搞短篇《鬼畜侦探 秃作》，以无厘头侦探破案形式恶搞伊头家系列角色与经典桥段。",
            tags = listOf("恶搞", "FD", "侦探", "伊头系列", "短篇"),
            matchKeywords = listOf(
                "hagesaku",
                "鬼畜探偵 禿作",
                "鬼畜探偵禿作",
                "禿作",
                "秃作"
            ),
            accentColor = 0xFF9F8926.toInt()
        )
    )

    val ai6Entries: List<ElfCatalogEntry> by lazy { entries.filter { it.engine == ElfEngine.AI6WIN } }
    val ai5Entries: List<ElfCatalogEntry> by lazy { entries.filter { it.engine == ElfEngine.AI5WIN } }

    private val byId: Map<String, ElfCatalogEntry> by lazy { entries.associateBy { it.id } }
    private val byGalGamesId: Map<Int, ElfCatalogEntry> by lazy { entries.associateBy { it.galGamesId } }

    private val SHIFT_JIS: Charset = runCatching { Charset.forName("Shift_JIS") }.getOrDefault(Charsets.ISO_8859_1)
    private val GBK: Charset = runCatching { Charset.forName("GBK") }.getOrDefault(Charsets.UTF_8)

    /** Exact AI5WIN.ini [CONFIG] TITLE= mappings mirrored from nunuhara/ai5-sdl2 main.c (lowercased keys). */
    private val AI5_INI_TITLE_TO_ENTRY_ID: Map<String, String> = mapOf(
        "～この世の果てで恋を唄う少女～" to "yuno",
        "この世の果てで恋を唄う少女YU-NO" to "yuno",
        "YU-NO - The Girl that Chants Love at the Edge of the World" to "yuno",
        "ｼｬﾝｸﾞﾘﾗ" to "shangrlia",
        "ｼｬﾝｸﾞﾘﾗ2" to "shangrlia",
        "遺作９８" to "isaku",
        "Isaku98" to "isaku",
        "AISHIMAI" to "aishimai",
        "DOUKYUSEI" to "doukyuusei",
        "同級生２" to "doukyuusei2",
        "Be-Yond" to "beyond",
        "下級生" to "kakyuusei",
        "臭作" to "shuusaku",
        "Refrain Blue" to "refrain_blue",
        "リフレインブルー" to "refrain_blue",
        "蓝色乐章" to "refrain_blue",
        "藍色樂章" to "refrain_blue"
    ).mapKeys { it.key.lowercase(Locale.ROOT) }

    /** S-box from libai5/src/arc/open.c for deterministic Doukyuusei 2 DL archive detection. */
    private val DOUKYUUSEI2_DL_SBOX: IntArray = intArrayOf(
        0x63, 0x93, 0x0B, 0xCD, 0x51, 0x8A, 0x60, 0xC5, 0xB0, 0xF0, 0x26, 0xF6, 0xA5, 0x3D, 0x34, 0x9E,
        0x84, 0xFB, 0x1D, 0xDA, 0x62, 0xD1, 0xDC, 0xE1, 0x24, 0x7C, 0xA3, 0x95, 0x48, 0xA1, 0x3B, 0xD9,
        0x41, 0x1C, 0xEA, 0x90, 0xA9, 0xCE, 0x01, 0xF1, 0x45, 0xFF, 0x92, 0x1F, 0x61, 0x50, 0x2F, 0xF5,
        0x8C, 0x85, 0x87, 0x71, 0x66, 0x8E, 0x17, 0x59, 0x9C, 0x91, 0x79, 0xEB, 0xF2, 0x68, 0x69, 0x7F,
        0x52, 0x42, 0xB7, 0xED, 0x4F, 0x14, 0x35, 0x94, 0xAD, 0x4B, 0xCA, 0x4C, 0xA2, 0xD3, 0xD5, 0x09,
        0x64, 0x19, 0x5D, 0x27, 0x76, 0x31, 0x22, 0xD4, 0xBB, 0xA6, 0x0F, 0x0D, 0x56, 0xDD, 0x80, 0x13,
        0xBF, 0x72, 0x5B, 0xA4, 0x70, 0xF3, 0x4E, 0x53, 0xB9, 0xC0, 0x5C, 0xFE, 0x55, 0xA8, 0xE3, 0x07,
        0x0E, 0x00, 0x7E, 0xEF, 0x44, 0x20, 0x9F, 0xBE, 0x3C, 0x0A, 0x2E, 0xC7, 0x28, 0xB8, 0xE0, 0x33,
        0x3E, 0xD8, 0x7D, 0x32, 0x11, 0x6F, 0xB2, 0x67, 0x2C, 0x40, 0x1A, 0xE6, 0x8F, 0xB6, 0x49, 0x1B,
        0x46, 0x6C, 0xE2, 0xDB, 0x75, 0x77, 0x6E, 0x2D, 0x89, 0xE8, 0x96, 0xA7, 0x97, 0x99, 0xE9, 0x47,
        0x81, 0xD6, 0xFA, 0x36, 0xC3, 0xDE, 0x6D, 0xE4, 0x5E, 0x58, 0x02, 0xE5, 0x18, 0xCF, 0xCC, 0x65,
        0xAB, 0x04, 0xF7, 0x54, 0x78, 0x30, 0x5A, 0xB3, 0xA0, 0x0C, 0x06, 0xD0, 0xFC, 0xC6, 0x03, 0xD7,
        0x74, 0x3A, 0xBD, 0xB5, 0xC8, 0xB1, 0x6B, 0x6A, 0x2B, 0x43, 0xC1, 0x8D, 0x12, 0x15, 0x8B, 0x88,
        0xC4, 0xBA, 0xCB, 0xDF, 0x3F, 0x38, 0x73, 0xF4, 0x98, 0x23, 0x9D, 0x10, 0xD2, 0xAF, 0xEC, 0x7B,
        0x1E, 0xF8, 0xB4, 0xC2, 0xF9, 0x82, 0x29, 0xEE, 0x9B, 0x2A, 0x5F, 0xBC, 0x4D, 0x16, 0xFD, 0x9A,
        0x4A, 0xC9, 0xE7, 0x57, 0x21, 0x83, 0x05, 0x25, 0xAE, 0x39, 0x7A, 0x08, 0xAC, 0x86, 0x37, 0xAA
    )

    private val AI6_EXACT_FILENAMES = setOf(
        "ai6win.exe",
        "ai6win_cn.exe",
        "ai6win_chs.exe",
        "ai6win_sc.exe",
        "ai6win_cht.exe",
        "ai6win_zh.exe",
        "ai6win.ini",
        "ai6win_cn.ini",
        "ai6win_chs.ini",
        "ai6win_sc.ini",
        "ai6win_cht.ini",
        "ai6win_zh.ini",
        "ai6win_gb.ini",
        "ai6.exe",
        "xermaoarchive.bin",
        "layer.arc"
    )

    private val AI5_EXACT_FILENAMES = setOf(
        "ai5win.exe",
        "ai5eng.exe",
        "ai5win_cn.exe",
        "ai5win_chs.exe",
        "ai5chn.exe",
        "ai5win.ini",
        "ai5eng.ini",
        "ai5sdl2.ini",
        "ai5win_cn.ini",
        "ai5win_chs.ini",
        "ai5chn.ini",
        "hagesaku.ini",
        "kisakudvd.ini",
        "syuusaku.ini",
        "shuusaku.ini",
        "syuusaku.exe",
        "shuusaku.exe",
        "aiwin.ini",
        "mes.dat",
        "pic.dat",
        "seq.dat",
        "movie.dat",
        "bgm.awd",
        "se.awd",
        "sysse.awd",
        "voice.awd",
        "bgm.awf",
        "se.awf",
        "voice.awf",
        "meschn.arc",
        "bgchn.arc",
        "script.arc",
        "scriph.arc",
        "bitmap.arc",
        "gcc.arc",
        "sequence.arc",
        "priv.arc",
        "event.arc",
        "every.arc",
        "voicemen.arc",
        "voicegirls.arc",
        "voiceother.arc",
        "voice1.arc",
        "voice2.arc",
        "voice3.arc"
    )

    /** Generic archive names shared by some AI6WIN releases; check AI6 INI/archive headers first. */
    private val AI5_GENERIC_ARC_NAMES = setOf(
        "bg.arc",
        "bgm.arc",
        "pic.arc",
        "seq.arc",
        "sysse.arc"
    )

    private val CHINESE_EXACT_FILENAMES = setOf(
        "xermaoarchive.bin",
        "xermaohook.dll",
        "hookcreatfilea.dll",
        "debris_chs.dat",
        "debris_chs.exe",
        "sf-express.exe",
        "sf-express.ini",
        "hanclub.ini",
        "ai5han.ini",
        "syuusak2.ini",
        "msg2chs.arc",
        "ai5win.cini",
        "ai5win_chs.cpk",
        "liblary.lib",
        "ai6win_cn.ini",
        "ai6win_chs.ini",
        "ai6win_sc.ini",
        "ai6win_cht.ini",
        "ai6win_zh.ini",
        "ai6win_cn.exe",
        "ai6win_chs.exe",
        "ai6win_sc.exe",
        "ai6win_cht.exe",
        "ai5win_cn.ini",
        "ai5win_chs.ini",
        "ai5win_cn.exe",
        "ai5win_chs.exe",
        "ai5chs.ini",
        "ai5chs.exe",
        "ai5chs.dll",
        "mes_chs.bin",
        "ai5cn.ini",
        "ai5chn.ini",
        "meschn.arc",
        "bgchn.arc",
        "scriph.arc",
        "mes_cn.arc",
        "mes_chs.arc",
        "mes_sc.arc",
        "mes_ai.arc",
        "data_cn.arc",
        "data_chs.arc",
        "data_sc.arc",
        "layer_cn.arc",
        "layer_sc.arc",
        "patch_cn.arc",
        "patch_chs.arc",
        "patch_sc.arc",
        "chs.arc",
        "cn.arc",
        "chs.tbl",
        "gbk.tbl",
        "chs.dll",
        "cn.dll",
        "gbk.dll",
        "ai6_cn.dll",
        "hook_cn.dll",
        "uif_config.json",
        "trans.json",
        "text.json",
        "translation.json",
        "translations.json",
        "ai_trans.json",
        "galtransl.json",
        "simhei.ttf",
        "simsun.ttc",
        "msyh.ttf",
        "msyh.ttc"
    )

    private val CHINESE_ASSET_EXTENSIONS = setOf(
        "exe", "ini", "cini", "arc", "bin", "dat", "mes", "dll", "ttf", "otf", "ttc", "tbl", "pak", "cpk", "lib", "bat", "zip", "cfg", "json"
    )

    private val CHINESE_CHS_STEM_EXTENSIONS = setOf("ini", "exe", "arc", "bin", "tbl", "dll")

    private val CHINESE_PATCH_SKIP_SUBDIRS = setOf(
        "voice", "voices", "voice_a", "voice_b", "voice_c",
        "sfx", "se", "bgm", "wav", "ogg",
        "movie", "movies", "cg", "bg",
        "save", "savedata", "save52", "save53", "save54",
        "ie501", "delenv", "directx", "redist",
        ".elfhub_backup", ".git"
    )

    private const val CHINESE_PATCH_MAX_SUBDIRS = 24
    private const val CHINESE_PATCH_MAX_SUBDIR_ENTRIES = 512

    private class NormalizedKeyword(
        val kw: String,
        val compactKw: String,
        val isPureAscii: Boolean,
        val endsWithDigit: Boolean,
        val baseScore: Int
    )

    private class NormalizedCatalogEntry(
        val entry: ElfCatalogEntry,
        val jaNorm: String,
        val zhNorm: String,
        val keywords: List<NormalizedKeyword>
    )

    private val normalizedCatalog: List<NormalizedCatalogEntry> by lazy {
        entries.map { entry ->
            val jaNorm = normalizeForMatch(entry.titleJa)
            val zhNorm = normalizeForMatch(entry.titleZh)
            val seen = LinkedHashSet<String>()
            seen.add(normalizeForMatch(entry.id))
            seen.add(jaNorm)
            seen.add(zhNorm)
            entry.matchKeywords.forEach { seen.add(normalizeForMatch(it)) }
            val keywords = ArrayList<NormalizedKeyword>(seen.size)
            for (kw in seen) {
                if (kw.length < 2) continue
                val isPureAscii = kw.all { it.code < 128 }
                val compactKw = if (isPureAscii) "" else kw.replace(" ", "")
                val hasDigit = kw.any { it.isDigit() }
                val endsWithDigit = kw.last().isDigit()
                val baseScore = kw.length * 12 + if (hasDigit) 36 else 0
                keywords.add(NormalizedKeyword(kw, compactKw, isPureAscii, endsWithDigit, baseScore))
            }
            NormalizedCatalogEntry(entry, jaNorm, zhNorm, keywords)
        }
    }

    private val GENERIC_SUBDIR_NAMES = setOf(
        "game", "data", "bin", "files", "install", "disc", "disc1", "cd", "cd1", "dvd", "win", "windows", "app"
    )

    private val ARCHIVE_EXTENSIONS = setOf(
        "zip", "rar", "7z", "iso", "mdf", "bin", "img", "tar", "gz", "xz", "bz2", "zst", "cab", "part", "tmp"
    )

    private val FRANCHISE_FAMILIES: List<Set<String>> = listOf(
        setOf("biniku", "biniku_gaiden"),
        setOf("gatenkei", "maro1", "maro2", "maro3"),
        setOf("words_worth", "words_worth_classic"),
        setOf("doukyuusei", "doukyuusei2", "doushuusei"),
        setOf("kakyuusei", "kakyuusei2"),
        setOf("kawarazakike", "kawarazakike2"),
        setOf("yukinojou", "yukinojou2"),
        setOf("datsuijan", "datsuijan2", "datsuijan3"),
        setOf("elf_wonderland", "elf_wonderland2"),
        setOf("isaku", "shuusaku", "kisaku", "tousaku", "hagesaku"),
        setOf("raimuiro_senkitan", "raimuiro_jankitan", "raimuiro_ryuukitan_x")
    )

    private val FD_WORD_REGEX = Regex("(^|[^a-z0-9])fd([^a-z0-9]|$)")

    fun findById(id: String): ElfCatalogEntry? = byId[id.trim().lowercase(Locale.ROOT)]

    fun findByGalGamesId(galGamesId: Int): ElfCatalogEntry? = byGalGamesId[galGamesId]

    fun isSameFranchise(idA: String, idB: String): Boolean {
        val a = idA.trim().lowercase(Locale.ROOT)
        val b = idB.trim().lowercase(Locale.ROOT)
        if (a.isEmpty() || b.isEmpty()) return false
        if (a == b) return true
        return FRANCHISE_FAMILIES.any { a in it && b in it }
    }

    fun isUnsupportedAvKingFileNames(fileNames: Collection<String>): Boolean {
        val low = fileNames.map { it.lowercase(Locale.ROOT) }.toSet()
        if ("avking.map" in low) return true
        return "avking.exe" in low && ("cg.bin" in low || "bg.bin" in low || "voice.bin" in low)
    }

    fun containsUnsupportedAvKingGame(dir: File, maxDepth: Int = 3): Boolean {
        if (!dir.isDirectory) return false
        val queue = ArrayDeque<Pair<File, Int>>()
        queue.add(dir to 0)
        while (queue.isNotEmpty()) {
            val (cur, depth) = queue.removeFirst()
            val children = cur.listFiles() ?: continue
            val names = children.filter { it.isFile }.map { it.name }
            if (isUnsupportedAvKingFileNames(names)) return true
            if (depth < maxDepth) {
                for (child in children) {
                    if (child.isDirectory && !child.name.startsWith(".")) {
                        queue.add(child to depth + 1)
                    }
                }
            }
        }
        return false
    }

    fun looksLikeElfFileNames(fileNames: Collection<String>): Boolean {
        val low = fileNames.map { it.lowercase(Locale.ROOT) }.toSet()
        if (low.any {
                it in AI6_EXACT_FILENAMES ||
                    it in AI5_EXACT_FILENAMES ||
                    it in AI5_GENERIC_ARC_NAMES ||
                    it.startsWith("ai6win") ||
                    it.startsWith("ai5win") ||
                    it.startsWith("ai5eng") ||
                    it == "mes.arc" ||
                    it == "mes_cn.arc" ||
                    it == "mes_chs.arc" ||
                    it == "mes_sc.arc" ||
                    it == "data.arc" ||
                    it == "start.mes" ||
                    it == "main.mes" ||
                    it.endsWith(".gpx") ||
                    it.endsWith(".gp8") ||
                    it.endsWith(".gcc") ||
                    it.endsWith(".g24") ||
                    it.endsWith(".akb") ||
                    it.endsWith(".awd") ||
                    it.endsWith(".awf")
            }
        ) {
            return true
        }
        return "music.arc" in low && "effect.arc" in low
    }

    fun hasExplicitEngineFiles(gameDir: File, engine: ElfEngine?): Boolean {
        if (engine == null) return false
        val snapshot = DirSnapshot.capture(gameDir) ?: return false
        return hasExplicitEngineFiles(snapshot, engine)
    }

    fun hasExplicitEngineFiles(snapshot: DirSnapshot, engine: ElfEngine?): Boolean {
        if (engine == null || snapshot.isEmpty) return false
        return when (engine) {
            ElfEngine.AI6WIN -> {
                if (snapshot.anyFileMatching { it in AI6_EXACT_FILENAMES || it.startsWith("ai6win") }) {
                    return true
                }
                if (snapshot.iniFiles.any {
                        val l = it.name.lowercase(Locale.ROOT)
                        l != "id.ini" && l != "desktop.ini" && looksLikeAi6Ini(it)
                    }
                ) {
                    return true
                }
                val hasAi6OnlyArcNames = snapshot.hasFile("layer.arc") ||
                    (snapshot.hasFile("music.arc") && snapshot.hasFile("effect.arc"))
                snapshot.arcFiles.any {
                    val l = it.name.lowercase(Locale.ROOT)
                    (l == "mes.arc" || l == "mes_cn.arc" || l == "mes_chs.arc" || l == "mes_sc.arc" ||
                        l == "data.arc" || l in AI5_GENERIC_ARC_NAMES) &&
                        looksLikeAi6Archive(it) == true &&
                        (hasAi6OnlyArcNames || !looksLikeKisakuAnimArchive(it))
                }
            }
            ElfEngine.AI5WIN -> {
                if (snapshot.anyFileMatching {
                        it in AI5_EXACT_FILENAMES || it.startsWith("ai5win") || it.startsWith("ai5eng")
                    }
                ) {
                    return true
                }
                snapshot.arcFiles.any {
                    val l = it.name.lowercase(Locale.ROOT)
                    (l == "mes.arc" || l == "data.arc" || l in AI5_GENERIC_ARC_NAMES) &&
                        looksLikeAi5Archive(it)
                }
            }
        }
    }

    /**
     * Detects whether [gameDir] itself is an AI6WIN or AI5WIN Elf game root by inspecting
     * executables, INI configuration files, binary archive index headers (`looksLikeAi6Ini` /
     * `looksLikeAi6Archive` before generic archive names), and loose script/CG formats.
     * Returns `null` when [gameDir] does not directly contain Elf engine files (allowing
     * callers such as `GameList.findElfGameRoot` to recurse cleanly into subfolders).
     */
    fun detectEngine(gameDir: File): ElfEngine? {
        val snapshot = DirSnapshot.capture(gameDir) ?: return null
        return detectEngine(snapshot)
    }

    fun detectEngine(snapshot: DirSnapshot): ElfEngine? {
        if (snapshot.isEmpty) return null

        if (snapshot.anyFileMatching { it in AI6_EXACT_FILENAMES || it.startsWith("ai6win") }) {
            return ElfEngine.AI6WIN
        }

        if (snapshot.anyFileMatching { it in AI5_EXACT_FILENAMES || it.startsWith("ai5win") || it.startsWith("ai5eng") }) {
            return ElfEngine.AI5WIN
        }

        // Check custom-named INI files for AI6WIN `[Script]` + `StartUp=` / `Encode=` markers
        // BEFORE checking generic archive names (bgm.arc/bg.arc/pic.arc/seq.arc/sysse.arc).
        for (ini in snapshot.iniFiles) {
            val lower = ini.name.lowercase(Locale.ROOT)
            if (lower != "id.ini" && lower != "desktop.ini") {
                if (looksLikeAi6Ini(ini)) return ElfEngine.AI6WIN
            }
        }

        // Distinguish AI6WIN vs AI5WIN archive table structure directly from mes*.arc / data.arc / generic .arc headers.
        val mesArc = snapshot.existingFile("mes.arc")
            ?: snapshot.existingFile("mes_cn.arc")
            ?: snapshot.existingFile("mes_chs.arc")
            ?: snapshot.existingFile("mes_sc.arc")
        val dataArc = snapshot.existingFile("data.arc")
        val hasAi6OnlyArcNames = snapshot.hasFile("layer.arc") ||
            (snapshot.hasFile("music.arc") && snapshot.hasFile("effect.arc"))
        val probeArcs = buildList {
            if (mesArc != null) add(mesArc)
            if (dataArc != null) add(dataArc)
            for (name in AI5_GENERIC_ARC_NAMES) {
                snapshot.existingFile(name)?.let { add(it) }
            }
        }
        var mesLooksAi6: Boolean? = null
        var mesLooksKisakuAnim = false
        for (arc in probeArcs) {
            val isAi6 = looksLikeAi6Archive(arc)
            if (arc === mesArc) mesLooksAi6 = isAi6
            if (isAi6 == true) {
                val isKisakuAnim = !hasAi6OnlyArcNames && looksLikeKisakuAnimArchive(arc)
                if (arc === mesArc) mesLooksKisakuAnim = isKisakuAnim
                if (!isKisakuAnim) {
                    return ElfEngine.AI6WIN
                }
            }
        }

        if (mesArc != null) {
            // mes*.arc is Elf-specific; if it is not AI6WIN (or matches kisaku-anim), treat as AI5WIN.
            if (mesLooksAi6 == false || mesLooksKisakuAnim) {
                return ElfEngine.AI5WIN
            }
        }

        if (dataArc != null && looksLikeAi5Archive(dataArc)) {
            return ElfEngine.AI5WIN
        }

        if (snapshot.hasFile("music.arc") && snapshot.hasFile("effect.arc") &&
            !snapshot.hasFile("rapidfire.arc") &&
            !snapshot.anyFileMatching { it.startsWith("ai5win") } &&
            (snapshot.hasFile("layer.arc") ||
                snapshot.arcFiles.any { looksLikeAi6Archive(it) == true })
        ) {
            return ElfEngine.AI6WIN
        }

        val looseMes = snapshot.existingFile("start.mes") ?: snapshot.existingFile("main.mes")
        if (looseMes != null && looksLikeAi6Script(looseMes)) {
            return ElfEngine.AI6WIN
        }

        if (snapshot.anyFileMatching { it in AI5_GENERIC_ARC_NAMES }) {
            return ElfEngine.AI5WIN
        }

        if (snapshot.anyFileMatching { lower ->
                lower == "start.mes" || lower == "main.mes" ||
                    lower.endsWith(".gpx") || lower.endsWith(".gp8") ||
                    lower.endsWith(".gcc") || lower.endsWith(".g24") || lower.endsWith(".akb")
            }
        ) {
            return ElfEngine.AI5WIN
        }

        return null
    }

    /**
     * Matches a local game directory against all 44 Elf catalog entries using INI `TITLE=`/`NAME=`
     * metadata, embedded PE executable title strings, structural fingerprints, engine consistency,
     * archive/folder hints, and normalized keyword scoring.
     */
    fun matchDirectory(gameDir: File, hints: List<String> = emptyList()): ElfCatalogEntry? {
        val snapshot = DirSnapshot.capture(gameDir)
        if (snapshot != null) {
            return matchDirectory(snapshot, hints, detectedEngine = null, alreadyResolved = false)
        }
        return matchDirectoryInternal(gameDir, scanSnap = null, detectedEngine = null, hints = hints)
    }

    fun matchDirectory(
        snapshot: DirSnapshot,
        hints: List<String> = emptyList(),
        detectedEngine: ElfEngine? = null,
        alreadyResolved: Boolean = false
    ): ElfCatalogEntry? {
        val scanSnap = if (alreadyResolved) snapshot else resolveEffectiveGameDirSnapshot(snapshot)
        val engine = detectedEngine ?: detectEngine(scanSnap)
        return matchDirectoryInternal(snapshot.dir, scanSnap, engine, hints)
    }

    /**
     * Matches an archive/folder display name against all 44 Elf catalog entries using the same
     * normalized, sequel-aware scorer as [matchDirectory].
     */
    fun matchHintName(hintName: String?, detectedEngine: ElfEngine? = null): ElfCatalogEntry? {
        val raw = hintName?.trim().orEmpty()
        if (raw.isEmpty()) return null
        val stem = stripArchiveExtension(raw)
        val corpus = normalizeForMatch(stem)
        if (corpus.isEmpty()) return null
        return scoreCorpus(corpus, corpus, emptyList(), detectedEngine)
    }

    private val AI5_EDITION_IDS = mapOf(
        "yuno" to "yuno-eng",
        "shangrlia" to "shangrlia2",
        "doukyuusei2" to "doukyuusei2-dl",
        "kisaku" to "kisaku-anim"
    )
    private const val LOCAL_AI5_EDITION_FILE = ".elfhub-ai5-edition"
    private val AI5_GAME_CONFIG_NAMES = listOf(
        "ai5win_chs.ini", "ai5win_cn.ini", "ai5chs.ini", "ai5cn.ini",
        "ai5eng.ini", "ai5win.ini", "elfimage/ai5win.ini", "syuusaku.ini", "shuusaku.ini",
        "aiwin.ini", "kisakudvd.ini", "hagesaku.ini", "ai.ini", "fanclub.ini"
    )
    private val AI5_CONFIG_SECTIONS = listOf(
        "[file]", "[files]", "[game]", "[config]", "[arc]", "[common]", "[system]",
        "[systemstate]", "[env]", "[mes]", "[graphics]"
    )
    private val AI5_AUXILIARY_INIS = setOf("ai5sdl2.ini", "desktop.ini", "id.ini", "autorun.ini")
    private val AI5_AUXILIARY_INI_TOKENS = listOf("uninst", "setup", "install", "mahjong")

    internal fun preserveLocalAi5Edition(
        gameRoot: File, gameId: String, sourceFolderName: String?, sourceWrappers: List<String>,
        encoding: String
    ) {
        val marker = File(gameRoot, LOCAL_AI5_EDITION_FILE)
        val entry = findById(gameId)
        val editionId = AI5_EDITION_IDS[entry?.id]
        val snapshot = if (editionId != null) DirSnapshot.capture(gameRoot) else null
        if (editionId != null && snapshot != null &&
            detectAi5GameId(snapshot, entry, true, sourceFolderName, sourceWrappers, encoding) == editionId
        ) {
            if (!matchesLocalAi5Edition(marker, editionId)) {
                Files.deleteIfExists(marker.toPath())
                marker.writeText(editionId)
            }
        } else {
            Files.deleteIfExists(marker.toPath())
        }
    }

    private fun matchesLocalAi5Edition(marker: File, editionId: String): Boolean =
        Files.isRegularFile(marker.toPath(), LinkOption.NOFOLLOW_LINKS) &&
            marker.length() == editionId.length.toLong() &&
            runCatching { marker.readText() }.getOrNull() == editionId

    /**
     * Resolves the exact `nunuhara/ai5-sdl2` `--game` ID for an AI5WIN directory, including
     * special edition variants (`yuno-eng`, `doukyuusei2-dl`, `shangrlia2`, `kisaku-anim`)
     * even after import renames the parent folder to the canonical catalog slug.
     *
     * When [knownEntry] is already known (e.g. during launcher scanning for built-in catalog IDs),
     * non-variant games return immediately with zero disk I/O and variant games skip expensive
     * full-directory/PE-executable matching.
     */
    @JvmOverloads
    fun detectAi5GameId(
        gameDir: File, knownEntry: ElfCatalogEntry? = null, encoding: String = AppSettings.ENCODING_AUTO
    ): String? {
        if (knownEntry != null && knownEntry.id !in AI5_EDITION_IDS) {
            return knownEntry.ai5GameId ?: knownEntry.id
        }
        val snapshot = DirSnapshot.capture(gameDir)
            ?: return knownEntry?.let { it.ai5GameId ?: it.id }
        return detectAi5GameId(snapshot, knownEntry, alreadyResolved = false, encoding = encoding)
    }

    fun detectAi5GameId(
        snapshot: DirSnapshot,
        knownEntry: ElfCatalogEntry? = null,
        alreadyResolved: Boolean = false,
        sourceFolderName: String? = null,
        sourceWrappers: List<String> = emptyList(),
        encoding: String = AppSettings.ENCODING_AUTO
    ): String? {
        if (knownEntry != null && knownEntry.id !in AI5_EDITION_IDS) {
            return knownEntry.ai5GameId ?: knownEntry.id
        }

        val gameDir = snapshot.dir
        val scanSnap = if (alreadyResolved) snapshot else resolveEffectiveGameDirSnapshot(snapshot)
        val scanDir = scanSnap.dir

        if (knownEntry != null) {
            val folderName = sourceFolderName ?: scanDir.name
            val dirNamesNorm = if (folderName.startsWith(".import_")) "" else normalizeForMatch(folderName)
            val editionId = AI5_EDITION_IDS.getValue(knownEntry.id)
            val editionName = normalizeForMatch(editionId)
            val hasExactEditionWrapper =
                (scanDir != gameDir && normalizeForMatch(gameDir.name) == editionName) ||
                    sourceWrappers.any { normalizeForMatch(it) == editionName }

            val baseTitles = setOf(knownEntry.id, knownEntry.titleJa, knownEntry.titleZh).map(::normalizeForMatch)
            val (configTitles, metadataTitles) = extractAi5EditionTitles(scanSnap, encoding)
            if (knownEntry.id == "yuno") {
                configTitles.firstNotNullOfOrNull(::matchYunoEditionTitle)?.let { return it }
                if (scanSnap.hasFile("ai5eng.exe") || scanSnap.hasFile("ai5eng.ini")) return editionId
                metadataTitles.firstNotNullOfOrNull(::matchYunoEditionTitle)?.let { return it }
            }
            val hasEditionFiles = when (knownEntry.id) {
                "shangrlia" -> scanSnap.anyFileMatching { it.contains("shangrlia2") }
                "doukyuusei2" -> hasDoukyuusei2DlArchive(scanSnap.arcFiles)
                "kisaku" -> {
                    if (scanSnap.arcFiles.any { looksLikeKisakuAnimArchive(it) }) return editionId
                    if (hasKisakuAiwinFiles(scanSnap)) return knownEntry.ai5GameId
                    scanSnap.anyFileMatching {
                        it.endsWith(".g24") || it.endsWith(".akb") || it.endsWith(".gcc")
                    }
                }
                else -> false
            }
            if (hasEditionFiles) return editionId
            for (raw in if (knownEntry.id == "yuno") emptyList() else configTitles + metadataTitles) {
                val isEditionTitle = when (knownEntry.id) {
                    "shangrlia" -> {
                        val t = raw.trim()
                        val n = normalizeForMatch(t)
                        t.contains("ｼｬﾝｸﾞﾘﾗ2") || t.contains("ｼｬﾝｸﾞﾘﾗ２") ||
                            t.contains("シャングリラ2") || t.contains("シャングリラ２") ||
                            n.contains("shangrlia2") || n.contains("shangrlia 2")
                    }
                    "doukyuusei2" -> {
                        val t = raw.trim()
                        val n = normalizeForMatch(t)
                        (t.contains("同級生2") || t.contains("同級生２") ||
                            t.contains("同级生2") || t.contains("同级生２") ||
                            n.contains("doukyuusei2") || n.contains("doukyusei2") ||
                            n.contains("doukyuusei 2") || n.contains("doukyusei 2")) &&
                            (containsAsciiKeyword(n, "dl") || t.contains("ＤＬ") ||
                                t.contains("ダウンロード") || t.contains("復刻") ||
                                containsAsciiKeyword(n, "dmm"))
                    }
                    "kisaku" -> {
                        val n = normalizeForMatch(raw)
                        (raw.contains("鬼作") && (raw.contains("アニメ") || raw.contains("完全版"))) ||
                            n.contains("kisaku anim")
                    }
                    else -> false
                }
                if (isEditionTitle) return editionId
                if (knownEntry.id == "kisaku" && raw.contains("kisaku", ignoreCase = true)) {
                    return knownEntry.ai5GameId
                }
                if (normalizeForMatch(raw) in baseTitles) return knownEntry.ai5GameId
            }

            val hasEditionFolder = when (knownEntry.id) {
                "yuno" -> dirNamesNorm.contains("yuno eng") || dirNamesNorm.contains("ai5eng")
                "shangrlia" -> dirNamesNorm.contains("shangrlia2") || dirNamesNorm.contains("shangrlia 2") ||
                    dirNamesNorm.contains("ｼｬﾝｸﾞﾘﾗ2") || dirNamesNorm.contains("シャングリラ2")
                "doukyuusei2" -> containsAsciiKeyword(dirNamesNorm, "dl") ||
                    containsAsciiKeyword(dirNamesNorm, "dmm") || dirNamesNorm.contains("復刻")
                "kisaku" -> dirNamesNorm.contains("anim") || dirNamesNorm.contains("アニメーション") ||
                    dirNamesNorm.contains("完全版")
                else -> false
            }
            val marker = scanSnap.existingFile(LOCAL_AI5_EDITION_FILE)
            return if (hasEditionFolder || hasExactEditionWrapper ||
                (marker != null && matchesLocalAi5Edition(marker, editionId))
            ) editionId else knownEntry.ai5GameId
        }

        val (configTitles, metadataTitles) = extractAi5EditionTitles(scanSnap, encoding)
        configTitles.firstNotNullOfOrNull(::matchYunoEditionTitle)?.let { return it }
        if (scanSnap.hasFile("ai5eng.ini") || scanSnap.hasFile("ai5eng.exe")) return "yuno-eng"
        if (scanSnap.hasFile("syuusaku.ini") || scanSnap.hasFile("shuusaku.ini") ||
            scanSnap.hasFile("syuusaku.exe") || scanSnap.hasFile("shuusaku.exe")
        ) {
            return "shuusaku"
        }
        if (scanSnap.hasFile("event.arc") && scanSnap.hasFile("every.arc")) return "kakyuusei"
        if (scanSnap.hasFile("voicemen.arc") || scanSnap.hasFile("voicegirls.arc") ||
            (scanSnap.hasFile("voice1.arc") && scanSnap.hasFile("voice2.arc") && scanSnap.hasFile("voice3.arc"))
        ) {
            return "refrain_blue"
        }

        for (rawTitle in configTitles + metadataTitles) {
            val trimmed = rawTitle.trim()
            val norm = normalizeForMatch(trimmed)
            matchYunoEditionTitle(rawTitle)?.let { return it }
            if (trimmed.contains("ｼｬﾝｸﾞﾘﾗ2") || trimmed.contains("ｼｬﾝｸﾞﾘﾗ２") ||
                trimmed.contains("シャングリラ2") || trimmed.contains("シャングリラ２") ||
                norm.contains("shangrlia2") || norm.contains("shangrlia 2")
            ) {
                return "shangrlia2"
            }
            if ((trimmed.contains("鬼作") && (trimmed.contains("アニメ") || trimmed.contains("完全版"))) ||
                norm.contains("kisaku anim")
            ) {
                return detectAi5GameId(snapshot, findById("kisaku"), alreadyResolved, sourceFolderName, sourceWrappers, encoding)
            }
            if ((trimmed.contains("同級生2") || trimmed.contains("同級生２") ||
                    trimmed.contains("同级生2") || trimmed.contains("同级生２") ||
                    norm.contains("doukyuusei2") || norm.contains("doukyusei2") ||
                    norm.contains("doukyuusei 2") || norm.contains("doukyusei 2")) &&
                (containsAsciiKeyword(norm, "dl") || trimmed.contains("ＤＬ") ||
                    trimmed.contains("ダウンロード") || trimmed.contains("復刻") ||
                    containsAsciiKeyword(norm, "dmm"))
            ) {
                return "doukyuusei2-dl"
            }
        }

        val dirNamesNorm = buildList {
            if (!gameDir.name.startsWith(".import_")) add(normalizeForMatch(gameDir.name))
            if (scanDir != gameDir && !scanDir.name.startsWith(".import_")) add(normalizeForMatch(scanDir.name))
        }.joinToString(" | ")

        val matched = matchDirectoryInternal(gameDir, scanSnap, detectEngine(scanSnap), emptyList())
        if (matched == null) {
            if (hasDoukyuusei2DlArchive(scanSnap.arcFiles)) return "doukyuusei2-dl"
            if (scanSnap.subdirsMatching { it == "savedatsui3" }.isNotEmpty() ||
                scanSnap.hasFile("aa_mj_voice.arc") ||
                (scanSnap.hasFile("ha_voice.arc") && scanSnap.hasFile("gcc.arc"))
            ) {
                return "datsuijan3"
            }
            if (dirNamesNorm.contains("shangrlia2") || dirNamesNorm.contains("shangrlia 2") ||
                scanSnap.anyFileMatching { it.contains("shangrlia2") }
            ) {
                return "shangrlia2"
            }
            return null
        }

        if (matched.id in AI5_EDITION_IDS) {
            return detectAi5GameId(snapshot, matched, alreadyResolved, sourceFolderName, sourceWrappers, encoding)
        }
        return matched.ai5GameId ?: matched.id
    }

    private fun hasKisakuAiwinFiles(snapshot: DirSnapshot): Boolean =
        snapshot.hasFile("mes.dat") || snapshot.hasFile("pic.dat") || snapshot.hasFile("seq.dat") ||
            snapshot.hasFile("kisakudvd.ini") || snapshot.hasFile("kisakudvd.exe") ||
            snapshot.hasFile("script.arc") || snapshot.hasFile("scriph.arc") ||
            snapshot.anyFileMatching { it.endsWith(".awd") || it.endsWith(".awf") }

    private fun matchYunoEditionTitle(title: String): String? = when {
        title == "YU-NO - The Girl that Chants Love at the Edge of the World" -> "yuno-eng"
        title.contains("YU-NO", ignoreCase = true) || title.contains("この世の果てで恋を唄う少女") ||
            title.contains("在世界尽头咏唱恋曲的少女") -> "yuno"
        else -> null
    }

    private fun selectAi5GameConfig(snapshot: DirSnapshot, encoding: String): File? {
        if (encoding != AppSettings.ENCODING_CP932) {
            val hasChs = snapshot.hasFile("chs.arc")
            if (hasChs || snapshot.hasFile("hata.arc")) snapshot.existingFile("ai5han.ini")?.let { return it }
            if (snapshot.hasFile("msg2chs.arc")) snapshot.existingFile("syuusak2.ini")?.let { return it }
            if (hasChs) snapshot.existingFile("hanclub.ini")?.let { return it }
            snapshot.existingFile("ai5chn.ini")?.let { return it }
            if (snapshot.hasFile("mes.chs") || snapshot.hasFile("bg.chs"))
                snapshot.existingFile("ai5win.cini")?.let { return it }
        }
        for (name in AI5_GAME_CONFIG_NAMES) {
            val config = if (name == "elfimage/ai5win.ini") {
                snapshot.subdirsMatching { it == "elfimage" }.firstOrNull()
                    ?.let { DirSnapshot.capture(it)?.existingFile("ai5win.ini") }
            } else snapshot.existingFile(name)
            if (config != null) return config
        }
        for (name in snapshot.allNames) {
            val lower = name.lowercase(Locale.ROOT)
            if ((!lower.endsWith(".ini") && !lower.endsWith(".cini")) || lower in AI5_AUXILIARY_INIS ||
                AI5_AUXILIARY_INI_TOKENS.any { it in lower } || !snapshot.isRegularFile(name)
            ) continue
            val prefix = readIniPrefix(File(snapshot.dir, name), 2047)?.lowercase(Locale.ROOT) ?: continue
            if (AI5_CONFIG_SECTIONS.any { it in prefix }) return File(snapshot.dir, name)
        }
        return null
    }

    private fun readIniPrefix(file: File, byteLimit: Int): String? = runCatching {
        file.inputStream().buffered().use { input ->
            val bytes = ByteArray(byteLimit)
            val length = input.read(bytes).coerceAtLeast(0)
            String(bytes, 0, length, Charsets.ISO_8859_1).substringBefore('\u0000')
        }
    }.getOrNull()

    private fun extractAi5EditionTitles(snapshot: DirSnapshot, encoding: String): Pair<List<String>, List<String>> {
        val config = selectAi5GameConfig(snapshot, encoding)
        val metadata = snapshot.existingFile("id.ini")?.let { readIniPrefix(it, 1023) }
        val metadataTitles = metadata?.lineSequence()?.mapNotNull { line ->
            val key = line.substringBefore('=').trimStart()
            if (!key.equals("name", ignoreCase = true) && !key.equals("title", ignoreCase = true))
                return@mapNotNull null
            line.substringAfter('=', "").trimStart().takeIf { it.isNotEmpty() }
        }?.flatMap { value ->
            val bytes = value.toByteArray(Charsets.ISO_8859_1)
            sequenceOf(String(bytes, Charsets.UTF_8), String(bytes, SHIFT_JIS), String(bytes, GBK))
        }?.distinct()?.toList().orEmpty()
        return config?.let { extractAi5ConfigTitles(it, encoding) }.orEmpty() to metadataTitles
    }

    private fun extractAi5ConfigTitles(file: File, encoding: String): List<String> {
        if (file.length() !in 1L..(128L * 1024L)) return emptyList()
        val text = readIniPrefix(file, file.length().toInt()) ?: return emptyList()
        var section = ""
        var key = ""
        var title: String? = null
        text.removePrefix("\u00ef\u00bb\u00bf").lineSequence().forEach { raw ->
            val line = raw.trim(::isAi5IniSpace)
            if (line.isEmpty() || line.startsWith(';') || line.startsWith('#')) return@forEach
            if (key.isNotEmpty() && isAi5IniSpace(raw.first())) {
                if (isAi5ConfigTitle(section, key)) title = stripAi5IniComment(line)
            } else if (line.startsWith('[')) {
                val name = stripAi5IniComment(line.substring(1))
                val end = name.indexOf(']')
                if (end >= 0) {
                    section = name.substring(0, end).lowercase(Locale.ROOT)
                    key = ""
                }
            } else {
                val assignment = stripAi5IniComment(line)
                val separator = assignment.indexOfAny(charArrayOf('=', ':'))
                if (separator >= 0) {
                    key = assignment.substring(0, separator).trimEnd(::isAi5IniSpace).lowercase(Locale.ROOT)
                    if (isAi5ConfigTitle(section, key)) {
                        title = assignment.substring(separator + 1).trim(::isAi5IniSpace)
                    }
                }
            }
        }
        val bytes = title?.takeIf { it.isNotEmpty() }?.toByteArray(Charsets.ISO_8859_1) ?: return emptyList()
        val cp932 = Charset.forName("windows-31j")
        val primary = when (encoding) {
            AppSettings.ENCODING_CP936 -> GBK
            AppSettings.ENCODING_UTF8 -> Charsets.UTF_8
            else -> cp932
        }
        return listOf(primary, cp932, GBK).distinct().map { String(bytes, it) }
    }

    private fun isAi5ConfigTitle(section: String, key: String): Boolean =
        (section == "config" && key == "title") || (section == "game" && key == "apptitle")

    private fun isAi5IniSpace(ch: Char): Boolean = ch in " \t\r\n\u000b\u000c"

    private fun stripAi5IniComment(value: String): String {
        val comment = value.indices.firstOrNull {
            it > 0 && value[it] == ';' && isAi5IniSpace(value[it - 1])
        }
        return value.substring(0, comment ?: value.length).trimEnd(::isAi5IniSpace)
    }

    /**
     * Detects local Chinese translation patches inside [gameDir], including ElfHub's
     * AI6WIN `xermaoarchive.bin` overlay, `AI6Win_CN.ini`, `AI6WIN_CN.exe`, `*_cn.*` / `*_chs.*`
     * game assets, bundled Chinese fonts, and GBK/CP936 INI declarations.
     */
    fun hasChinesePatch(gameDir: File): Boolean {
        val snapshot = DirSnapshot.capture(gameDir) ?: return false
        return hasChinesePatch(snapshot, alreadyResolved = false)
    }

    fun hasChinesePatch(snapshot: DirSnapshot, alreadyResolved: Boolean = false): Boolean {
        val scanSnap = if (alreadyResolved) snapshot else resolveEffectiveGameDirSnapshot(snapshot)
        val candidateSnaps = if (scanSnap.dir == snapshot.dir) {
            listOf(snapshot)
        } else {
            listOf(snapshot, scanSnap)
        }

        for (baseSnap in candidateSnaps) {
            if (hasChinesePatchFiles(baseSnap)) return true

            val iniFilesToCheck = ArrayList<File>(baseSnap.iniFiles)
            val hasRmtArc = baseSnap.hasFile("rmt.arc")

            // Check known CN patch and nested asset subdirectories one level deep.
            val subdirs = baseSnap.subdirsMatching { it !in CHINESE_PATCH_SKIP_SUBDIRS }
            var checkedSubdirs = 0
            for (sub in subdirs) {
                if (checkedSubdirs >= CHINESE_PATCH_MAX_SUBDIRS) break
                checkedSubdirs++
                val subLower = sub.name.lowercase(Locale.ROOT)
                val subSnap = DirSnapshot.capture(sub, maxNonMediaEntries = CHINESE_PATCH_MAX_SUBDIR_ENTRIES) ?: continue
                if (hasChinesePatchFiles(subSnap)) return true
                if ((subLower == "cn" || subLower == "chs" || subLower == "cht" || subLower == "zh" ||
                        subLower.contains("汉化") || subLower.contains("漢化")) &&
                    subSnap.anyFileMatching { lower ->
                        lower.substringAfterLast('.', "") in CHINESE_ASSET_EXTENSIONS
                    }
                ) {
                    return true
                }
                // Kawarazakike 2 Chinese patch places loose translated UI .rmt files alongside rmt.arc.
                if (hasRmtArc && subLower == "rmt" &&
                    subSnap.anyFileMatching { it.endsWith(".rmt") }
                ) {
                    return true
                }
                if (subLower == "elfimage" || subLower == "data") {
                    iniFilesToCheck.addAll(subSnap.iniFiles)
                }
                if (subLower == "elfimage" && subSnap.hasFile("rmt.arc")) {
                    val rmtDir = subSnap.subdirsMatching { it == "rmt" }.firstOrNull()
                    val rmtSnap = rmtDir?.let {
                        DirSnapshot.capture(it, maxNonMediaEntries = CHINESE_PATCH_MAX_SUBDIR_ENTRIES)
                    }
                    if (rmtSnap?.anyFileMatching { it.endsWith(".rmt") } == true) {
                        return true
                    }
                }
            }

            // Check INI files for explicit Chinese codepage / GBK / SimHei font declarations.
            for (ini in iniFilesToCheck) {
                if (ini.length() > 128L * 1024L) continue
                val text = readTextCandidates(ini).joinToString("\n").lowercase(Locale.ROOT)
                if (text.contains("codepage=936") ||
                    text.contains("cp=936") ||
                    text.contains("encoding=gbk") ||
                    text.contains("encoding=cp936") ||
                    text.contains("simhei") ||
                    text.contains("simsun") ||
                    text.contains("microsoft yahei") ||
                    text.contains("黑体") ||
                    text.contains("宋体") ||
                    text.contains("微软雅黑")
                ) {
                    return true
                }
            }
        }

        return false
    }

    private fun isChinesePatchFileName(lower: String): Boolean {
        if (lower in CHINESE_EXACT_FILENAMES) return true

        val ext = lower.substringAfterLast('.', "")
        if (ext !in CHINESE_ASSET_EXTENSIONS) return false

        val stem = lower.substringBeforeLast('.', lower)
        return stem.endsWith("_cn") ||
            stem.endsWith("_chs") ||
            stem.endsWith("_cht") ||
            stem == "mes_sc" ||
            stem == "data_sc" ||
            stem == "layer_sc" ||
            stem.endsWith("_tc") ||
            stem.endsWith("_zh") ||
            stem.endsWith("-cn") ||
            stem.endsWith("-chs") ||
            stem.endsWith("chs") && ext in CHINESE_CHS_STEM_EXTENSIONS ||
            lower.contains("_cn_") ||
            lower.contains("_chs_") ||
            lower.contains("_cht_") ||
            lower.startsWith("sourcehansanscn") ||
            lower.startsWith("notosanssc") ||
            lower.startsWith("notoserifsc") ||
            lower.startsWith("wqy") ||
            lower.contains("汉化") ||
            lower.contains("漢化") ||
            lower.contains("中文") ||
            lower.contains("简中") ||
            lower.contains("繁中") ||
            lower.contains("简体") ||
            lower.contains("繁體") ||
            lower.contains("繁体")
    }

    private fun hasChinesePatchFiles(snapshot: DirSnapshot): Boolean =
        snapshot.anyFileMatching(::isChinesePatchFileName)

    private fun stripArchiveExtension(raw: String): String {
        var cur = raw.trim()
        while (true) {
            val dot = cur.lastIndexOf('.')
            if (dot <= 0 || dot >= cur.length - 1) break
            val ext = cur.substring(dot + 1).lowercase(Locale.ROOT)
            if (ext in ARCHIVE_EXTENSIONS) {
                cur = cur.substring(0, dot).trim()
            } else {
                break
            }
        }
        return cur.ifBlank { raw.trim() }
    }

    private fun hasBinikuContext(normalizedText: String): Boolean {
        if (normalizedText.isEmpty()) return false
        return containsAsciiKeyword(normalizedText, "biniku") ||
            normalizedText.contains("媚肉") ||
            normalizedText.contains("meirou")
    }

    private fun hasStrongBinikuGaidenIndicator(normalizedText: String): Boolean {
        if (normalizedText.isEmpty()) return false
        return normalizedText.contains("番外") ||
            containsAsciiKeyword(normalizedText, "gaiden") ||
            containsAsciiKeyword(normalizedText, "bangai") ||
            normalizedText.contains("律子の溜息") ||
            normalizedText.contains("律子之叹") ||
            normalizedText.contains("律子之嘆") ||
            normalizedText.contains("由紀の香り") ||
            normalizedText.contains("由纪之香") ||
            normalizedText.contains("由紀之香") ||
            normalizedText.contains("ネイキッド") ||
            containsAsciiKeyword(normalizedText, "ritsuko") ||
            containsAsciiKeyword(normalizedText, "tameiki") ||
            containsAsciiKeyword(normalizedText, "yuki no kaori") ||
            normalizedText.contains("外传") ||
            normalizedText.contains("外傳")
    }

    private fun hasBinikuGaidenIndicator(titleOrDirText: String, fullText: String = titleOrDirText): Boolean {
        if (hasStrongBinikuGaidenIndicator(titleOrDirText) || hasStrongBinikuGaidenIndicator(fullText)) {
            return true
        }
        // Only treat `fd` as a biniku_gaiden indicator when it appears in the game dir / title / hint
        // paired with Biniku context (never from bare `fd` or `由纪` inside unrelated files/readmes).
        return hasBinikuContext(titleOrDirText) && FD_WORD_REGEX.containsMatchIn(titleOrDirText)
    }

    private fun matchDirectoryInternal(
        gameDir: File,
        scanSnap: DirSnapshot?,
        detectedEngine: ElfEngine?,
        hints: List<String>
    ): ElfCatalogEntry? {
        val scanDir = scanSnap?.dir ?: gameDir
        val iniFiles = scanSnap?.iniFiles.orEmpty()

        // 1. Exact INI TITLE=/NAME= check (case-insensitive, respecting detectedEngine).
        val iniTitles = extractIniTitles(iniFiles)
        for (rawTitle in iniTitles) {
            val key = rawTitle.trim().lowercase(Locale.ROOT)
            AI5_INI_TITLE_TO_ENTRY_ID[key]?.let { id ->
                byId[id]?.let { entry ->
                    if (detectedEngine == null || detectedEngine == entry.engine) {
                        return entry
                    }
                }
            }
        }

        val normalizedHints = hints.mapNotNull { h ->
            val cleaned = normalizeForMatch(stripArchiveExtension(h))
            cleaned.takeIf { it.isNotEmpty() }
        }
        val preCheckText = buildList {
            if (!gameDir.name.startsWith(".import_")) add(normalizeForMatch(gameDir.name))
            if (scanDir != gameDir && !scanDir.name.startsWith(".import_")) add(normalizeForMatch(scanDir.name))
            iniTitles.forEach { add(normalizeForMatch(it)) }
            addAll(normalizedHints)
        }.joinToString(" | ")
        val gaidenIndicated = hasBinikuGaidenIndicator(preCheckText, preCheckText)

        // Exact structural fingerprints (unique per-game configs / unique base VSDs).
        if (scanSnap != null) {
            if (scanSnap.hasFile("syuusaku.ini") || scanSnap.hasFile("shuusaku.ini") ||
                scanSnap.hasFile("syuusaku.exe") || scanSnap.hasFile("shuusaku.exe")
            ) {
                return byId["shuusaku"]
            }
            if (scanSnap.hasFile("ai5eng.ini") || scanSnap.hasFile("ai5eng.exe")) return byId["yuno"]
            if (scanSnap.hasFile("event.arc") && scanSnap.hasFile("every.arc")) {
                return byId["kakyuusei"]
            }
            if (scanSnap.hasFile("voicemen.arc") || scanSnap.hasFile("voicegirls.arc") ||
                (scanSnap.hasFile("voice1.arc") && scanSnap.hasFile("voice2.arc") && scanSnap.hasFile("voice3.arc"))
            ) {
                return byId["refrain_blue"]
            }
            if (scanSnap.subdirsMatching { it == "savedatsui3" }.isNotEmpty() ||
                scanSnap.hasFile("aa_mj_voice.arc") ||
                (scanSnap.hasFile("ha_voice.arc") && scanSnap.hasFile("gcc.arc"))
            ) {
                return byId["datsuijan3"]
            }
            if (!gaidenIndicated && (
                    (scanSnap.hasFile("ev98a_l.vsd") && scanSnap.hasFile("ev98a_r.vsd")) ||
                        (scanSnap.hasFile("ev132a.vsd") && scanSnap.hasFile("ai6win.exe"))
                    )
            ) {
                return byId["biniku"]
            }
        }

        // Extract embedded UTF-16LE title strings from AI6WIN/AI5WIN/Menu executables.
        val exeTitles = extractExeTitles(scanSnap?.exeFiles.orEmpty())
        val authoritativeTitles = LinkedHashSet<String>().apply {
            addAll(iniTitles)
            addAll(exeTitles)
        }.toList()

        // 2. Build normalized search corpus from INI/EXE titles, folder name, archive/folder hints, and filenames.
        val corpusParts = mutableListOf<String>()
        authoritativeTitles.forEach { corpusParts += normalizeForMatch(it) }
        if (!gameDir.name.startsWith(".import_")) {
            val dirNorm = normalizeForMatch(gameDir.name)
            corpusParts += dirNorm
            if (dirNorm in GENERIC_SUBDIR_NAMES) {
                gameDir.parentFile?.name
                    ?.takeIf { !it.startsWith(".import_") }
                    ?.let { corpusParts += normalizeForMatch(it) }
            }
        }
        if (scanDir != gameDir && !scanDir.name.startsWith(".import_")) {
            corpusParts += normalizeForMatch(scanDir.name)
        }
        corpusParts.addAll(normalizedHints)
        val titleAndDirCorpus = corpusParts.filter { it.isNotEmpty() }.joinToString(" | ")
        val corpusFiles = scanSnap?.filesMatching { lower ->
            lower.endsWith(".exe") || lower.endsWith(".ini") ||
                lower.endsWith(".txt") || lower.endsWith(".md") || lower.endsWith(".url")
        }.orEmpty()
        corpusFiles.forEach { file ->
            val lower = file.name.lowercase(Locale.ROOT)
            val stem = lower.substringBeforeLast('.')
            if (!stem.startsWith("ai5") && !stem.startsWith("ai6") &&
                stem != "setup" && stem != "uninst" && stem != "copying" &&
                stem != "readme" && stem != "ogglicensej" && stem != "menu" &&
                stem != "3dconfig" && stem != "id"
            ) {
                corpusParts += normalizeForMatch(stem)
            }
        }

        val normalizedTitleCorpus = authoritativeTitles.map { normalizeForMatch(it) }.filter { it.isNotEmpty() }
        val fullCorpus = corpusParts.filter { it.isNotEmpty() }.joinToString(" | ")
        if (fullCorpus.isEmpty()) return null
        return scoreCorpus(fullCorpus, titleAndDirCorpus, normalizedTitleCorpus, detectedEngine)
    }

    private fun scoreCorpus(
        fullCorpus: String,
        titleAndDirCorpus: String,
        normalizedTitleCorpus: List<String>,
        detectedEngine: ElfEngine?
    ): ElfCatalogEntry? {
        val compactCorpus = fullCorpus.replace(" ", "")
        val hasBiniku = hasBinikuContext(fullCorpus)
        val hasGaidenIndicator = hasBinikuGaidenIndicator(titleAndDirCorpus, fullCorpus)
        val hasWordsWorthContext = containsAsciiKeyword(fullCorpus, "words worth") ||
            containsAsciiKeyword(fullCorpus, "wordsworth") ||
            fullCorpus.contains("ワーズ・ワース") ||
            fullCorpus.contains("ワーズワース")
        val hasClassicEditionHint = containsAsciiKeyword(titleAndDirCorpus, "classic") ||
            containsAsciiKeyword(titleAndDirCorpus, "win95") ||
            containsAsciiKeyword(titleAndDirCorpus, "wordsworth99") ||
            containsAsciiKeyword(titleAndDirCorpus, "words worth 99") ||
            titleAndDirCorpus.contains("经典原版")

        var bestEntry: ElfCatalogEntry? = null
        var bestScore = 0

        for (norm in normalizedCatalog) {
            val entry = norm.entry
            var score = 0
            var matchedAny = false

            // Check authoritative INI/EXE titles first for exact match.
            for (titleNorm in normalizedTitleCorpus) {
                if (titleNorm == norm.jaNorm || titleNorm == norm.zhNorm) {
                    score = maxOf(score, 600 + titleNorm.length * 10)
                    matchedAny = true
                }
            }

            // Score all pre-normalized curated keywords plus catalog slug ID.
            for (nkw in norm.keywords) {
                if (containsNormalizedKeyword(fullCorpus, compactCorpus, nkw)) {
                    matchedAny = true
                    var kwScore = nkw.baseScore
                    // Penalize base-title keywords when every occurrence in the corpus is
                    // immediately followed by a sequel digit (2/3), so sequels win cleanly.
                    if (!nkw.endsWithDigit && isFollowedOnlyBySequelDigit(fullCorpus, compactCorpus, nkw)) {
                        kwScore = maxOf(1, kwScore / 8)
                    }
                    if (kwScore > score) {
                        score = kwScore
                    }
                }
            }

            // Fan-disc / spin-off disambiguation: biniku_gaiden frequently inherits base biniku's
            // AI6WIN.exe & id.ini title; when gaiden indicators appear in corpus/hints, ensure
            // biniku_gaiden decisively outranks base biniku's exact EXE title score.
            if (entry.id == "biniku_gaiden" && hasGaidenIndicator && (matchedAny || hasBiniku)) {
                matchedAny = true
                score = maxOf(score, 1200)
            }
            if (entry.id == "words_worth_classic" && hasWordsWorthContext && hasClassicEditionHint) {
                matchedAny = true
                score = maxOf(score, 900)
            }

            if (!matchedAny) continue

            // Engine consistency tie-breaker when real engine files were detected.
            if (detectedEngine != null) {
                score += if (entry.engine == detectedEngine) 45 else -25
            }

            if (score > bestScore) {
                bestScore = score
                bestEntry = entry
            }
        }

        return if (bestScore > 0) bestEntry else null
    }

    private fun isSequelDigitAt(text: String, afterIdx: Int): Boolean {
        var p = afterIdx
        while (p < text.length && text[p] == ' ') p++
        if (p >= text.length) return false
        val ch = text[p]
        if (ch != '2' && ch != '3') return false
        val next = p + 1
        return next >= text.length || !text[next].isDigit()
    }

    private fun isFollowedOnlyBySequelDigit(
        corpus: String,
        compactCorpus: String,
        nkw: NormalizedKeyword
    ): Boolean {
        val kw = nkw.kw
        if (nkw.isPureAscii) {
            var start = 0
            var foundAny = false
            while (true) {
                val idx = corpus.indexOf(kw, start)
                if (idx < 0) break
                val beforeOk = idx == 0 || !isAsciiWordChar(corpus[idx - 1])
                val afterIdx = idx + kw.length
                val afterOk = afterIdx >= corpus.length || !isAsciiWordChar(corpus[afterIdx])
                if (beforeOk && afterOk) {
                    foundAny = true
                    if (!isSequelDigitAt(corpus, afterIdx)) return false
                }
                start = idx + 1
            }
            return foundAny
        }

        var foundAny = false
        var start = 0
        while (true) {
            val idx = corpus.indexOf(kw, start)
            if (idx < 0) break
            foundAny = true
            if (!isSequelDigitAt(corpus, idx + kw.length)) return false
            start = idx + 1
        }
        if (foundAny) return true

        val compactKw = nkw.compactKw
        if (compactKw.length < 2) return false
        start = 0
        while (true) {
            val idx = compactCorpus.indexOf(compactKw, start)
            if (idx < 0) break
            foundAny = true
            if (!isSequelDigitAt(compactCorpus, idx + compactKw.length)) return false
            start = idx + 1
        }
        return foundAny
    }

    private fun isAsciiWordChar(ch: Char): Boolean =
        ch in 'a'..'z' || ch in 'A'..'Z' || ch in '0'..'9'

    private fun containsAsciiKeyword(corpus: String, kw: String): Boolean {
        var start = 0
        while (true) {
            val idx = corpus.indexOf(kw, start)
            if (idx < 0) return false
            val beforeOk = idx == 0 || !isAsciiWordChar(corpus[idx - 1])
            val afterIdx = idx + kw.length
            val afterOk = afterIdx >= corpus.length || !isAsciiWordChar(corpus[afterIdx])
            if (beforeOk && afterOk) return true
            start = idx + 1
        }
    }

    /**
     * Checks whether [corpus] contains [nkw]. ALL pure-ASCII keywords require ASCII word boundaries
     * (so e.g. "classmates" never matches "underclassmates" and "elle" never matches "installer").
     * CJK / mixed-script keywords also support whitespace-stripped matching so spaced titles like
     * "あしたの雪之丞 2" or "河原崎家の一族 2" match cleanly.
     */
    private fun containsNormalizedKeyword(
        corpus: String,
        compactCorpus: String,
        nkw: NormalizedKeyword
    ): Boolean {
        if (nkw.isPureAscii) {
            return containsAsciiKeyword(corpus, nkw.kw)
        }
        if (corpus.contains(nkw.kw)) return true
        val compactKw = nkw.compactKw
        // Also match when corpus has extra spaces between CJK and digits (e.g. "あしたの雪之丞 2" vs "あしたの雪之丞2")
        if (compactKw.length >= 2 && compactCorpus.contains(compactKw)) {
            return true
        }
        return false
    }

    /**
     * Normalizes full-width ASCII/digits, `_` / `-` separators, Roman numerals (`Ⅹ`->`x`),
     * and repeated whitespace for reliable cross-locale title matching.
     */
    private fun normalizeForMatch(raw: String): String {
        val sb = StringBuilder(raw.length)
        var pendingSpace = false
        for (ch in raw) {
            val mapped = when (ch) {
                in '\uFF01'..'\uFF5E' -> {
                    val ascii = (ch.code - 0xFEE0).toChar()
                    if (ascii == '_' || ascii == '-') ' ' else ascii
                }
                '_', '-', '\u3000' -> ' '
                'Ⅹ', 'ⅹ' -> 'x'
                'Ⅱ', 'ⅱ' -> '2'
                'Ⅲ', 'ⅲ' -> '3'
                'Ⅳ', 'ⅳ' -> '4'
                else -> ch
            }
            if (mapped.isWhitespace()) {
                if (sb.isNotEmpty()) pendingSpace = true
            } else {
                if (pendingSpace) {
                    sb.append(' ')
                    pendingSpace = false
                }
                sb.append(mapped.lowercaseChar())
            }
        }
        return sb.toString()
    }

    private fun extractIniTitles(files: List<File>): List<String> {
        val iniFiles = files.filter {
            it.name.lowercase(Locale.ROOT).endsWith(".ini") &&
                it.length() in 1L..(128L * 1024L)
        }
        if (iniFiles.isEmpty()) return emptyList()

        val titles = LinkedHashSet<String>()
        for (ini in iniFiles) {
            for (text in readTextCandidates(ini)) {
                var currentSection = ""
                text.lineSequence().forEach { rawLine ->
                    val line = rawLine.trim()
                    if (line.isEmpty() || line.startsWith(";") || line.startsWith("#")) {
                        return@forEach
                    }
                    if (line.startsWith("[") && line.endsWith("]")) {
                        currentSection = line.substring(1, line.length - 1).trim().lowercase(Locale.ROOT)
                        return@forEach
                    }
                    val eq = line.indexOf('=')
                    if (eq <= 0) return@forEach
                    val key = line.substring(0, eq).trim().lowercase(Locale.ROOT)
                    val isAllowedName = key == "name" &&
                        (currentSection == "cdinfo" || currentSection == "config" || currentSection == "game")
                    if (key == "title" || key == "gametitle" || key == "windowtitle" ||
                        key == "gamename" || isAllowedName
                    ) {
                        val value = line.substring(eq + 1).trim().trim('"')
                        if (value.isNotEmpty()) titles += value
                    }
                }
            }
        }
        return titles.toList()
    }

    /**
     * Scans AI6WIN/AI5WIN/Menu PE executables for UTF-16LE window-title strings stored next to
     * Elf's `Software\elf` registry key in `.rsrc` StringTable blocks.
     */
    private fun extractExeTitles(files: List<File>): List<String> {
        val exes = files.filter { file ->
            val lower = file.name.lowercase(Locale.ROOT)
            lower.endsWith(".exe") && file.length() in 32_768L..(4L * 1024L * 1024L) &&
                (lower.startsWith("ai6") || lower.startsWith("ai5") || lower == "menu.exe")
        }.sortedWith(
            compareBy<File> { file ->
                val lower = file.name.lowercase(Locale.ROOT)
                when {
                    lower.startsWith("ai6win") || lower.startsWith("ai5win") || lower.startsWith("ai5eng") -> 0
                    lower.startsWith("ai6") || lower.startsWith("ai5") -> 1
                    else -> 2
                }
            }.thenBy { it.name.lowercase(Locale.ROOT) }
        ).take(4)
        if (exes.isEmpty()) return emptyList()

        fun isUsefulExeTitle(s: String): Boolean {
            if (s.length < 2) return false
            val low = s.lowercase(Locale.ROOT)
            if (low.contains("software\\elf") || low.contains("software/elf")) return false
            if (low.endsWith(".dll") || low.endsWith(".exe") || low.endsWith(".ini")) return false
            if (s.any { it.code >= 0x3000 }) return true
            val asciiLetters = s.count { it in 'A'..'Z' || it in 'a'..'z' }
            return asciiLetters >= 3 && '\\' !in s && '/' !in s
        }

        val out = LinkedHashSet<String>()
        for (exe in exes) {
            val bytes = runCatching { exe.readBytes() }.getOrNull() ?: continue
            val idx = indexOfUtf16LeIgnoreCase(bytes, "Software\\elf")
            if (idx < 0) continue
            // Inspect a 512-byte window around `Software\elf`, keeping UTF-16LE parity aligned to `idx`.
            var p = (idx - 256).coerceAtLeast(0)
            if (((idx - p) and 1) != 0) p++
            val end = (idx + 256).coerceAtMost(bytes.size)
            val sb = StringBuilder()
            while (p + 1 < end) {
                val ch = ((bytes[p].toInt() and 0xFF) or ((bytes[p + 1].toInt() and 0xFF) shl 8)).toChar()
                p += 2
                val printable = ch.code >= 0x20 && ch.code != 0x7F &&
                    (ch.code < 0x80 || ch.code in 0x3000..0x9FFF || ch.code in 0xFF00..0xFFEF)
                if (printable) {
                    sb.append(ch)
                } else {
                    if (sb.length >= 2) {
                        val s = sb.toString().trim()
                        if (isUsefulExeTitle(s)) {
                            out += s
                        }
                    }
                    sb.setLength(0)
                }
            }
            if (sb.length >= 2) {
                val s = sb.toString().trim()
                if (isUsefulExeTitle(s)) out += s
            }
        }
        return out.toList()
    }

    private fun indexOfUtf16LeIgnoreCase(haystack: ByteArray, asciiNeedle: String): Int {
        val needleLen = asciiNeedle.length
        val byteLen = needleLen * 2
        if (byteLen == 0 || haystack.size < byteLen) return -1
        val lower = asciiNeedle.lowercase(Locale.ROOT)
        val upper = asciiNeedle.uppercase(Locale.ROOT)
        val limit = haystack.size - byteLen
        outer@ for (i in 0..limit) {
            for (j in 0 until needleLen) {
                val lo = haystack[i + j * 2].toInt() and 0xFF
                val hi = haystack[i + j * 2 + 1].toInt() and 0xFF
                if (hi != 0) continue@outer
                val cLo = lower[j].code
                val cHi = upper[j].code
                if (lo != cLo && lo != cHi) continue@outer
            }
            return i
        }
        return -1
    }

    private fun looksLikeUtf16Le(bytes: ByteArray): Boolean {
        if (bytes.size >= 2 && bytes[0] == 0xFF.toByte() && bytes[1] == 0xFE.toByte()) return true
        if (bytes.size < 4 || (bytes.size and 1) != 0) return false
        val pairs = minOf(bytes.size / 2, 128)
        var zeroHigh = 0
        var zeroLow = 0
        for (i in 0 until pairs) {
            val lo = bytes[i * 2].toInt() and 0xFF
            val hi = bytes[i * 2 + 1].toInt() and 0xFF
            if (hi == 0 && lo in 0x09..0x7E) zeroHigh++
            if (lo == 0 && hi in 0x09..0x7E) zeroLow++
        }
        return zeroHigh >= maxOf(4, pairs / 3) && zeroLow == 0
    }

    private fun readTextCandidates(file: File): List<String> {
        val bytes = runCatching { file.readBytes() }.getOrNull() ?: return emptyList()
        val out = LinkedHashSet<String>()
        if (bytes.size >= 2 && bytes[0] == 0xFF.toByte() && bytes[1] == 0xFE.toByte()) {
            out += String(bytes, 2, bytes.size - 2, Charsets.UTF_16LE)
            return out.toList()
        }
        if (looksLikeUtf16Le(bytes)) {
            out += String(bytes, Charsets.UTF_16LE)
            return out.toList()
        }
        out += String(bytes, Charsets.UTF_8).removePrefix("\uFEFF")
        out += String(bytes, SHIFT_JIS)
        out += String(bytes, GBK)
        return out.toList()
    }

    private fun resolveEffectiveGameDirSnapshot(snapshot: DirSnapshot): DirSnapshot {
        if (hasAnyGameFiles(snapshot)) return snapshot
        for (sub in snapshot.candidateSubdirs) {
            val subSnap = DirSnapshot.capture(sub) ?: continue
            if (hasAnyGameFiles(subSnap)) return subSnap
        }
        return snapshot
    }

    fun hasAnyGameFiles(dir: File): Boolean {
        val snapshot = DirSnapshot.capture(dir) ?: return false
        return hasAnyGameFiles(snapshot)
    }

    fun hasAnyGameFiles(snapshot: DirSnapshot): Boolean {
        return snapshot.anyFileMatching { lower ->
            lower in AI6_EXACT_FILENAMES ||
                lower in AI5_EXACT_FILENAMES ||
                lower in AI5_GENERIC_ARC_NAMES ||
                lower == "mes.arc" ||
                lower == "mes_cn.arc" ||
                lower == "mes_chs.arc" ||
                lower == "mes_sc.arc" ||
                lower == "data.arc" ||
                lower == "start.mes" ||
                lower == "main.mes"
        }
    }

    private fun looksLikeAi6Ini(file: File): Boolean {
        val len = file.length()
        if (len <= 0L || len > 128 * 1024L) return false
        return runCatching {
            val raw = file.readBytes()
            val text = when {
                raw.size >= 2 && raw[0] == 0xFF.toByte() && raw[1] == 0xFE.toByte() ->
                    String(raw, 2, raw.size - 2, Charsets.UTF_16LE)
                looksLikeUtf16Le(raw) ->
                    String(raw, Charsets.UTF_16LE)
                else ->
                    String(raw, Charsets.ISO_8859_1)
            }.lowercase(Locale.ROOT)
            text.contains("[script]") && (text.contains("startup") || text.contains("encode") || text.contains("[layer]"))
        }.getOrDefault(false)
    }

    private fun looksLikeAi6Script(file: File): Boolean {
        val len = file.length()
        if (len < 12L || len > 16 * 1024 * 1024L) return false
        return runCatching {
            RandomAccessFile(file, "r").use { raf ->
                val sampleSize = minOf(len, 512L).toInt()
                val buf = ByteArray(sampleSize)
                raf.readFully(buf)
                val ckptCnt = readLe32(buf, 0)
                val base = 4L + ckptCnt * 4L
                if (ckptCnt > 65536L || base >= len || base + 4L > sampleSize) return@use false
                var p = base.toInt()
                var ops = 0
                while (p < sampleSize && ops < 12) {
                    val op = buf[p++].toInt() and 0xFF
                    val valid = op <= 0x1D || (op in 0x32..0x43) || op >= 0xFA
                    if (!valid) return@use false
                    when {
                        op == 0x0A || op == 0x0B || op == 0x33 -> {
                            while (p < sampleSize && buf[p].toInt() != 0) p++
                            if (p >= sampleSize) break
                            p++
                        }
                        op == 0x14 || op == 0x15 || op == 0x16 || op == 0x19 || op == 0x1A || op == 0x32 -> {
                            if (p + 4 > sampleSize) break
                            p += 4
                        }
                        op == 0x1B -> {
                            if (p + 1 > sampleSize) break
                            p += 1
                        }
                    }
                    ops++
                }
                ops >= 3
            }
        }.getOrDefault(false)
    }

    private fun isValidAi6FixedEntry(
        hdr: ByteArray,
        entryOff: Int,
        obfMode: Int,
        le: Boolean,
        hdrEnd: Long,
        fileLen: Long
    ): Boolean {
        if (entryOff + 272 > hdr.size) return false
        var n = 0
        while (n < 260 && hdr[entryOff + n].toInt() != 0) n++
        if (n <= 0 || !isValidAi6EntryName(hdr, entryOff, n, obfMode)) return false
        val packed = if (le) readLe32(hdr, entryOff + 260) else readBe32(hdr, entryOff + 260)
        val offset = if (le) readLe32(hdr, entryOff + 268) else readBe32(hdr, entryOff + 268)
        return if (packed > 0L) {
            offset >= hdrEnd && offset <= fileLen && packed <= fileLen - offset
        } else {
            offset <= fileLen
        }
    }

    private fun isValidAi6VarEntry(
        vhdr: ByteArray,
        entryOff: Int,
        idxEnd: Long,
        obfMode: Int,
        le: Boolean,
        fileLen: Long
    ): Int {
        if (entryOff + 14 > vhdr.size) return -1
        val n = vhdr[entryOff].toInt() and 0xFF
        val entryBytes = 1 + n + 12
        if (n !in 1..255 || entryOff + entryBytes > vhdr.size || (entryOff.toLong() + entryBytes.toLong()) > idxEnd) {
            return -1
        }
        var an = 0
        while (an < n && vhdr[entryOff + 1 + an].toInt() != 0) an++
        if (an <= 0 || !isValidAi6EntryName(vhdr, entryOff + 1, an, obfMode)) return -1
        val mOff = entryOff + 1 + n
        val packed = if (le) readLe32(vhdr, mOff) else readBe32(vhdr, mOff)
        val offset = if (le) readLe32(vhdr, mOff + 8) else readBe32(vhdr, mOff + 8)
        val boundsOk = if (packed > 0L) {
            offset >= idxEnd && offset <= fileLen && packed <= fileLen - offset
        } else {
            offset <= fileLen
        }
        return if (boundsOk) entryOff + entryBytes else -1
    }

    /**
     * Inspects the binary header of an `.arc` file using ElfHub's AI6WIN archive formats
     * (`ai6_arc.c`): 272-byte fixed records (obfuscated `sub (n-k+1)`, `sub (n-k)`, or plain;
     * BE32 or LE32) and Silky variable-length index tables.
     * Validates >= 2 entries when `count >= 2` (or when index holds >= 2 variable entries).
     */
    private fun looksLikeAi6Archive(file: File): Boolean? {
        val fileLen = file.length()
        if (fileLen < 18L) return null
        return runCatching {
            RandomAccessFile(file, "r").use { raf ->
                if (fileLen >= 276L) {
                    val fixedRead = minOf(fileLen, 4L + 272L * 2L).toInt()
                    val hdr = ByteArray(fixedRead)
                    raf.readFully(hdr)
                    val countU = readLe32(hdr, 0)
                    val hdrEnd = 4L + countU * 272L
                    if (countU in 1L..1_000_000L && hdrEnd <= fileLen) {
                        val needSecond = countU >= 2L
                        for (obfMode in intArrayOf(1, 2, 0)) {
                            for (le in booleanArrayOf(false, true)) {
                                if (!isValidAi6FixedEntry(hdr, 4, obfMode, le, hdrEnd, fileLen)) continue
                                if (!needSecond || isValidAi6FixedEntry(hdr, 4 + 272, obfMode, le, hdrEnd, fileLen)) {
                                    return@use true
                                }
                            }
                        }
                    }
                }

                // Fallback probe: Silky / older AI6WIN variable-length index table
                raf.seek(0L)
                val vhdr = ByteArray(minOf(fileLen, 640L).toInt())
                raf.readFully(vhdr)
                val idxSize = readLe32(vhdr, 0)
                val hdrEnd = 4L + idxSize
                if (idxSize in 14L..(32L * 1024L * 1024L) && hdrEnd <= fileLen && vhdr.size >= 18) {
                    for (obfMode in intArrayOf(2, 1, 0)) {
                        for (le in booleanArrayOf(false, true)) {
                            val nextOff = isValidAi6VarEntry(vhdr, 4, hdrEnd, obfMode, le, fileLen)
                            if (nextOff < 0) continue
                            if (nextOff.toLong() >= hdrEnd ||
                                isValidAi6VarEntry(vhdr, nextOff, hdrEnd, obfMode, le, fileLen) >= 0
                            ) {
                                return@use true
                            }
                        }
                    }
                }
                false
            }
        }.getOrNull()
    }

    /**
     * Checks whether [file] uses Kisaku Animation Complete's 272-byte BE32 `sub (n-k+1)` archive format.
     */
    private fun looksLikeKisakuAnimArchive(file: File): Boolean {
        val fileLen = file.length()
        if (fileLen < 276L) return false
        return runCatching {
            RandomAccessFile(file, "r").use { raf ->
                val readLen = minOf(fileLen, 4L + 272L * 2L).toInt()
                val hdr = ByteArray(readLen)
                raf.readFully(hdr)
                val countU = readLe32(hdr, 0)
                val hdrEnd = 4L + countU * 272L
                if (countU !in 1L..1_000_000L || hdrEnd > fileLen) return@use false
                if (!isValidAi6FixedEntry(hdr, 4, obfMode = 1, le = false, hdrEnd = hdrEnd, fileLen = fileLen)) {
                    return@use false
                }
                countU < 2L || isValidAi6FixedEntry(hdr, 4 + 272, obfMode = 1, le = false, hdrEnd = hdrEnd, fileLen = fileLen)
            }
        }.getOrDefault(false)
    }

    /**
     * Checks whether [file] uses Doukyuusei 2 DL's 39-byte S-box archive index format.
     */
    private fun looksLikeDoukyuusei2DlArchive(file: File): Boolean {
        val fileLen = file.length()
        if (fileLen < 43L) return false
        return runCatching {
            RandomAccessFile(file, "r").use { raf ->
                val readLen = minOf(fileLen, 4L + 39L * 2L).toInt()
                val buf = ByteArray(readLen)
                raf.readFully(buf)
                val countU = readLe32(buf, 0)
                val hdrEnd = 4L + countU * 39L
                if (countU !in 1L..100_000L || hdrEnd > fileLen) return@use false

                fun checkEntry(off: Int): Boolean {
                    if (off + 39 > buf.size) return false
                    val dec = ByteArray(39)
                    for (i in 0 until 39) {
                        val sboxIdx = (41 - (buf[off + i].toInt() and 0xFF)) and 0xFF
                        dec[i] = DOUKYUUSEI2_DL_SBOX[sboxIdx].toByte()
                    }
                    if (dec[38].toInt() != 0) return false
                    val entryOff = readLe32(dec, 0)
                    val entrySize = readLe32(dec, 4)
                    if (entrySize > 0L && (entryOff < hdrEnd || entryOff > fileLen || entrySize > fileLen - entryOff)) {
                        return false
                    }
                    if (entrySize == 0L && entryOff > fileLen) return false
                    var nlen = 0
                    while (nlen < 30 && dec[8 + nlen].toInt() != 0) nlen++
                    if (nlen <= 0) return false
                    return isValidAi6EntryName(dec, 8, nlen, obfMode = 0)
                }

                if (!checkEntry(4)) return@use false
                countU < 2L || checkEntry(4 + 39)
            }
        }.getOrDefault(false)
    }

    private fun hasDoukyuusei2DlArchive(files: List<File>): Boolean {
        val arcs = files.filter { it.name.lowercase(Locale.ROOT).endsWith(".arc") }
            .sortedBy {
                when (it.name.lowercase(Locale.ROOT)) {
                    "mes.arc" -> 0
                    "data.arc" -> 1
                    "bg.arc" -> 2
                    else -> 3
                }
            }
            .take(6)
        return arcs.any { looksLikeDoukyuusei2DlArchive(it) }
    }

    /**
     * Verifies whether an `.arc` file matches a known AI5WIN archive table structure
     * (Doukyuusei 2 DL S-box or standard XOR-obfuscated fixed-record index) so a random
     * non-Elf `data.arc` is never misclassified as AI5WIN.
     */
    private fun looksLikeAi5Archive(file: File): Boolean {
        if (looksLikeDoukyuusei2DlArchive(file)) return true
        val fileLen = file.length()
        if (fileLen < 24L) return false
        return runCatching {
            RandomAccessFile(file, "r").use { raf ->
                val readLen = minOf(fileLen, 4L + 0x318L).toInt()
                val buf = ByteArray(readLen)
                raf.readFully(buf)
                val countU = readLe32(buf, 0)
                if (countU !in 1L..200_000L) return@use false
                val avail = readLen - 4
                val nameLengths = intArrayOf(0x0C, 0x10, 0x14, 0x18, 0x1E, 0x20, 0x100)
                for (nameLen in nameLengths) {
                    val esz = nameLen + 8
                    val hdrEnd = 4L + countU * esz.toLong()
                    if (hdrEnd > fileLen) continue
                    if (countU >= 2L && avail >= esz * 2) {
                        val nameKey = buf[4 + nameLen - 1].toInt() and 0xFF
                        var nameOk = true
                        var hasChar = false
                        for (j in 0 until nameLen) {
                            val dec = (buf[4 + j].toInt() and 0xFF) xor nameKey
                            if (dec == 0) break
                            if (dec < 0x20 || dec == 0x7F) {
                                nameOk = false
                                break
                            }
                            hasChar = true
                        }
                        if (!nameOk || !hasChar) continue
                        val a0 = readLe32(buf, 4 + nameLen)
                        val b0 = readLe32(buf, 4 + nameLen + 4)
                        val a1 = readLe32(buf, 4 + esz + nameLen)
                        val b1 = readLe32(buf, 4 + esz + nameLen + 4)
                        // Try offset = b (size = a) and offset = a (size = b) using off0 == hdrEnd.
                        for (offsetFirst in booleanArrayOf(false, true)) {
                            val rawOff0 = if (offsetFirst) a0 else b0
                            val rawSz0 = if (offsetFirst) b0 else a0
                            val rawOff1 = if (offsetFirst) a1 else b1
                            val rawSz1 = if (offsetFirst) b1 else a1
                            val offKey = rawOff0 xor hdrEnd
                            val off1 = rawOff1 xor offKey
                            if (off1 < hdrEnd || off1 > fileLen) continue
                            val sz0 = off1 - hdrEnd
                            val szKey = rawSz0 xor sz0
                            val sz1 = rawSz1 xor szKey
                            if (off1 + sz1 <= fileLen) {
                                if (countU == 2L && off1 + sz1 == fileLen) return@use true
                                if (countU >= 3L && avail >= esz * 3) {
                                    val rawOff2 = if (offsetFirst) readLe32(buf, 4 + esz * 2 + nameLen) else readLe32(buf, 4 + esz * 2 + nameLen + 4)
                                    val off2 = rawOff2 xor offKey
                                    if (off2 == off1 + sz1 && off2 <= fileLen) return@use true
                                }
                            }
                        }
                    } else if (countU == 1L && avail >= esz) {
                        if (buf[4 + nameLen - 1].toInt() != 0) continue
                        var nameOk = buf[4].toInt() != 0
                        for (j in 0 until nameLen) {
                            val c = buf[4 + j].toInt() and 0xFF
                            if (c == 0) break
                            if (c < 0x20 || c == 0x7F) {
                                nameOk = false
                                break
                            }
                        }
                        if (!nameOk) continue
                        val a = readLe32(buf, 4 + nameLen)
                        val b = readLe32(buf, 4 + nameLen + 4)
                        if ((b == hdrEnd && b + a == fileLen) || (a == hdrEnd && a + b == fileLen)) {
                            return@use true
                        }
                    }
                }
                false
            }
        }.getOrDefault(false)
    }

    private fun isValidAi6EntryName(buf: ByteArray, off: Int, len: Int, obfMode: Int): Boolean {
        var hasDot = false
        var hasNonSpace = false
        for (k in 0 until len) {
            val raw = buf[off + k].toInt() and 0xFF
            val dec = when (obfMode) {
                1 -> (raw - (len - k + 1)) and 0xFF
                2 -> (raw - (len - k)) and 0xFF
                else -> raw
            }
            if (dec < 0x20 || dec == 0x7F) return false
            if (dec == '<'.code || dec == '>'.code || dec == ':'.code || dec == '"'.code ||
                dec == '|'.code || dec == '?'.code || dec == '*'.code) return false
            if (dec != 0x20) hasNonSpace = true
            if (dec == '.'.code) hasDot = true
        }
        return hasNonSpace && hasDot
    }

    private fun readLe32(buf: ByteArray, off: Int): Long {
        return (buf[off].toLong() and 0xFFL) or
            ((buf[off + 1].toLong() and 0xFFL) shl 8) or
            ((buf[off + 2].toLong() and 0xFFL) shl 16) or
            ((buf[off + 3].toLong() and 0xFFL) shl 24)
    }

    private fun readBe32(buf: ByteArray, off: Int): Long {
        return ((buf[off].toLong() and 0xFFL) shl 24) or
            ((buf[off + 1].toLong() and 0xFFL) shl 16) or
            ((buf[off + 2].toLong() and 0xFFL) shl 8) or
            (buf[off + 3].toLong() and 0xFFL)
    }
}
