//! Safety of received files handed to the OS: names, executable types and
//! the Mark of the Web.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::path::Path;

/// Characters that change how a name is shown without being visible:
/// bidi controls (U+202E turns `fdp.exe` into `exe.pdf`), zero-width
/// characters and other Unicode format (Cf) characters.
fn is_invisible_format(c: char) -> bool {
    matches!(c,
        '\u{00AD}' | '\u{061C}' | '\u{180E}'
        | '\u{200B}'..='\u{200F}'
        | '\u{202A}'..='\u{202E}'
        | '\u{2060}'..='\u{2064}'
        | '\u{2066}'..='\u{206F}'
        | '\u{FEFF}'
        | '\u{FFF9}'..='\u{FFFB}')
}

/// A sender's file name made safe to show and to write: no path or
/// reserved characters, no control or invisible format characters, and no
/// leading dots or trailing dots/spaces (Windows drops those, which could
/// change the extension it sees).
pub fn clean_file_name(name: &str) -> String {
    let clean: String = name
        .chars()
        .filter(|c| {
            !matches!(c, '/' | '\\' | ':' | '*' | '?' | '"' | '<' | '>' | '|')
                && !c.is_control()
                && !is_invisible_format(*c)
        })
        .collect();
    clean.trim().trim_start_matches('.').trim_end_matches(['.', ' ']).to_owned()
}

/// Extensions that Windows runs or interprets as code. Telegram Desktop's
/// list (core/mime_type.cpp, `kExecutable`, Windows branch, GPLv3).
const EXECUTABLE: &str = "ad ade adp ahk app application appref-ms asp aspx asx bas bat bin cab cdxml \
cer cfg cgi chi chm cmd cnt com conf cpl crt csh der diagcab dll drv eml \
exe fon fxp gadget grp hlp hpj hta htt inf ini ins inx isp isu its jar jnlp \
job js jse jsp key ksh lexe library-ms lnk local lua mad maf mag mam \
manifest maq mar mas mat mau mav maw mcf mda mdb mde mdt mdw mdz mht mhtml \
mjs mmc mof msc msg msh msh1 msh2 msh1xml msh2xml mshxml msi msp mst ops \
osd paf pcd phar php php3 php4 php5 php7 phps php-s pht phtml pif pl plg pm \
pod prf prg ps1 ps2 ps1xml ps2xml psc1 psc2 psd1 psm1 pssc pst py py3 pyc \
pyd pyi pyo pyw pyzw pyz rb reg rgs scf scr sct search-ms settingcontent-ms \
sh shb shs slk sys swf t tmp u3p url vb vbe vbp vbs vbscript vdx vsmacros \
vsd vsdm vsdx vss vssm vssx vst vstm vstx vsw vsx vtx website wlua ws wsc \
wsf wsh xbap xll xlsb xlsm xnk xs";

/// Whether opening `name` would run code: judged on the name as it will be
/// written (after `clean_file_name`), case-insensitively.
pub fn is_executable_name(name: &str) -> bool {
    let clean = clean_file_name(name);
    let Some((_, ext)) = clean.rsplit_once('.') else { return false };
    let ext = ext.to_ascii_lowercase();
    !ext.is_empty() && EXECUTABLE.split_ascii_whitespace().any(|e| e == ext)
}

/// Marks `path` as downloaded from the Internet (zone 3), so SmartScreen,
/// Office Protected View and script hosts treat it as untrusted. Best effort:
/// file systems without alternate data streams (FAT) just skip it.
pub fn mark_from_internet(path: &Path) {
    #[cfg(windows)]
    {
        let mut stream = path.as_os_str().to_owned();
        stream.push(":Zone.Identifier");
        if let Err(e) = std::fs::write(&stream, b"[ZoneTransfer]\r\nZoneId=3\r\n") {
            log::debug!("mark of the web not written: {e}");
        }
    }
    #[cfg(not(windows))]
    let _ = path;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bidi_and_invisible_characters_are_removed() {
        assert_eq!(clean_file_name("invoice\u{202E}fdp.exe"), "invoicefdp.exe");
        assert_eq!(clean_file_name("a\u{200B}b\u{2066}c\u{FEFF}.txt"), "abc.txt");
        assert_eq!(clean_file_name("..\\..\\evil.bat"), "evil.bat");
        assert_eq!(clean_file_name("report.exe. . "), "report.exe");
        assert_eq!(clean_file_name("con:tents?.pdf"), "contents.pdf");
        assert_eq!(clean_file_name("Résumé 2026.pdf"), "Résumé 2026.pdf");
    }

    #[test]
    fn executable_types_are_detected() {
        for name in ["setup.EXE", "x.lnk", "a.js", "run.ps1", "invoice\u{202E}fdp.exe", "trailing.exe. ", "s.scr", "p.msi"] {
            assert!(is_executable_name(name), "{name}");
        }
        for name in ["photo.jpg", "doc.pdf", "notes.txt", "archive.zip", "noext", "exe", ".exe", "video.mp4"] {
            assert!(!is_executable_name(name), "{name}");
        }
    }

    #[cfg(windows)]
    #[test]
    fn mark_of_the_web_is_written() {
        let dir = std::env::temp_dir().join(format!("tz-motw-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let file = dir.join("x.txt");
        std::fs::write(&file, b"hi").unwrap();
        mark_from_internet(&file);
        let mut stream = file.as_os_str().to_owned();
        stream.push(":Zone.Identifier");
        let zone = std::fs::read_to_string(&stream).unwrap();
        assert!(zone.contains("ZoneId=3"));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
