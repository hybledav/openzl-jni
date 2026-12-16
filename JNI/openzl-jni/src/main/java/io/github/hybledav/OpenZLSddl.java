package io.github.hybledav;

import java.util.Locale;
import java.util.Objects;

/**
 * Utilities for compiling Simple Data Description Language (SDDL) documents.
 */
public final class OpenZLSddl {
    private OpenZLSddl() {}

    /**
     * Compiles an SDDL description into the binary form accepted by the native engine.
     *
     * @param source human readable SDDL source
     * @param includeDebugInfo whether to embed debug metadata for better diagnostics
     * @param verbosity compiler verbosity level; higher values yield more logging
     * @return the compiled bytecode ready to be provided to {@link OpenZLCompressor#configureSddl(byte[])}
     * @throws OpenZLSddlException if the compiler rejects the description
     */
    public static byte[] compile(String source, boolean includeDebugInfo, int verbosity) {
        Objects.requireNonNull(source, "source");
        OpenZLNative.load();
        return requireOutput(compileNative(source, includeDebugInfo, verbosity), source.length());
    }

    /**
     * Compiles an SDDL description and uses the caller's source name in compiler diagnostics.
     * The source name is a label, such as a file name or URI.
     *
     * @param source human readable SDDL source
     * @param sourceName label to display in diagnostics
     * @param includeDebugInfo whether to embed debug metadata for better diagnostics
     * @param verbosity compiler verbosity level
     * @return the compiled bytecode ready to be provided to {@link OpenZLCompressor#configureSddl(byte[])}
     * @throws OpenZLSddlException if the compiler rejects the description
     */
    public static byte[] compile(String source, String sourceName, boolean includeDebugInfo, int verbosity) {
        Objects.requireNonNull(source, "source");
        Objects.requireNonNull(sourceName, "sourceName");
        OpenZLNative.load();
        return requireOutput(compileNamedNative(source, sourceName, includeDebugInfo, verbosity), source.length());
    }

    private static byte[] requireOutput(byte[] compiled, int sourceLength) {
        if (compiled == null || compiled.length == 0) {
            throw new IllegalStateException(String.format(Locale.ROOT,
                    "SDDL compiler returned no data for input of length %d", sourceLength));
        }
        return compiled;
    }

    private static native byte[] compileNative(String source, boolean includeDebugInfo, int verbosity);
    private static native byte[] compileNamedNative(String source, String sourceName, boolean includeDebugInfo,
                                                    int verbosity);
}
