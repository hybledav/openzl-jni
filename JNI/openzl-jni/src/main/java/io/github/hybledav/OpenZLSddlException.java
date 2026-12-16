package io.github.hybledav;

import java.util.regex.Pattern;

/** An SDDL compiler diagnostic. The exception message includes the source excerpt when available. */
public final class OpenZLSddlException extends IllegalArgumentException {
    private static final long serialVersionUID = 1L;
    private static final Pattern SOURCE_RANGE = Pattern.compile("[0-9]+(?:-[0-9]+|:[0-9]+(?:-[0-9]+)?)");

    private final String sourceName;
    private final String location;

    OpenZLSddlException(String message, String sourceName) {
        super(message);
        this.sourceName = sourceName;
        this.location = findLocation(message, sourceName);
    }

    private static String findLocation(String message, String sourceName) {
        // The compiler's formatted header begins with the full source label and range when available.
        String prefix = sourceName + ":";
        if (!message.startsWith(prefix)) {
            return "";
        }
        int end = message.indexOf(": ", prefix.length());
        if (end < 0 || !SOURCE_RANGE.matcher(message).region(prefix.length(), end).matches()) {
            return "";
        }
        return message.substring(0, end);
    }

    /** The label supplied to the compiler, or {@code <jni>} by default. */
    public String sourceName() {
        return sourceName;
    }

    /** The compiler's one-based line and byte column range, or an empty string if no location is available. */
    public String location() {
        return location;
    }
}
