package org.teavm.classlib.java.lang;

/**
 * java.lang.Character.UnicodeBlock as far as Shattered Pixel Dungeon 4.0.3 uses it
 * (messages.ArabicUtils: of(char) compared with ARABIC). TeaVM 0.16's class library has no
 * UnicodeBlock; its name mapping turns this top-level class into java.lang.Character$UnicodeBlock.
 * Every character outside U+0600..U+06FF is reported as one "other" block.
 */
public final class TCharacter$UnicodeBlock {
    public static final TCharacter$UnicodeBlock ARABIC = new TCharacter$UnicodeBlock("ARABIC");
    private static final TCharacter$UnicodeBlock OTHER = new TCharacter$UnicodeBlock("OTHER");
    private final String name;

    private TCharacter$UnicodeBlock(String name) {
        this.name = name;
    }

    public static TCharacter$UnicodeBlock of(char c) {
        return of((int) c);
    }

    public static TCharacter$UnicodeBlock of(int codePoint) {
        return codePoint >= 0x0600 && codePoint <= 0x06FF ? ARABIC : OTHER;
    }

    @Override
    public String toString() {
        return name;
    }
}
