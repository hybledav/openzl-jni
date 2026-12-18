package io.github.hybledav;

import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertDoesNotThrow;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class TestOpenZLBuildIdentity {
    @Test
    void packagedNativeLibraryReportsMatchingBuildIdentity() {
        assertTrue(OpenZLBuildIdentity.ID.matches("[0-9a-f]{64}"));
        assertDoesNotThrow(OpenZLNative::load);
        assertDoesNotThrow(() -> OpenZLNative.verifyIdentity(OpenZLBuildIdentity.ID));
    }

    @Test
    void mismatchedBuildReportsBothIdentities() {
        String other = "another-build";
        UnsatisfiedLinkError failure = assertThrows(UnsatisfiedLinkError.class,
                () -> OpenZLNative.verifyIdentity(other));
        assertTrue(failure.getMessage().contains(OpenZLBuildIdentity.ID));
        assertTrue(failure.getMessage().contains(other));
        assertThrows(UnsatisfiedLinkError.class, () -> OpenZLNative.verifyIdentity(null));
    }
}
