package surf.afk.zan;

import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/**
 * Plain-JDK unit test suite for {@link PlayAuthState} covering all state transitions,
 * BAL background rejection, queued resolution cancel/supersede guards, scope parsing,
 * and stable error normalization.
 */
public final class PlayAuthStateTest {
    private static void check(boolean cond, String msg) {
        if (!cond) throw new AssertionError("FAIL: " + msg);
    }

    private static void testDirectAuthorizedAndDuplicateDrop() {
        PlayAuthState st = new PlayAuthState();
        check(st.stage() == PlayAuthState.Stage.IDLE && st.activeRequestId() == 0, "initial idle");
        check(!st.begin(0) && !st.begin(-5), "reject non-positive requestId");
        check(st.begin(10), "begin(10)");
        check(st.isActiveAuthorizing(10) && !st.isActiveResolving(10), "authorizing(10)");
        check(!st.completeResolution(10), "cannot completeResolution while authorizing");
        check(!st.completeDirect(9), "wrong requestId ignored");
        check(st.completeDirect(10), "completeDirect(10)");
        check(st.stage() == PlayAuthState.Stage.IDLE && st.activeRequestId() == 0, "back to idle");
        check(!st.completeDirect(10), "duplicate completeDirect dropped");
        check(!st.failAuthorizing(10), "late failAuthorizing dropped");
    }

    private static void testTwoStageResolutionAndDuplicateDrop() {
        PlayAuthState st = new PlayAuthState();
        check(st.begin(21), "begin(21)");
        check(st.markResolving(21), "markResolving(21)");
        check(st.isActiveResolving(21) && !st.isActiveAuthorizing(21), "resolving(21)");
        check(!st.markResolving(21), "duplicate markResolving dropped");
        check(!st.completeDirect(21), "completeDirect dropped while resolving");
        check(!st.failAuthorizing(21), "failAuthorizing dropped while resolving");
        check(st.completeResolution(21), "completeResolution(21)");
        check(st.stage() == PlayAuthState.Stage.IDLE, "idle after resolution complete");
        check(!st.completeResolution(21), "duplicate completeResolution dropped");
        check(!st.failResolution(21), "late onDestroy failResolution dropped after completion");
    }

    private static void testBackgroundRejectionNeverEntersResolving() {
        PlayAuthState st = new PlayAuthState();
        check(st.begin(28), "begin(28)");
        // Backgrounded before resolution: failAuthorizing returns to IDLE without entering RESOLVING
        check(st.failAuthorizing(28), "failAuthorizing(28) on !Host.isResumed()");
        check(st.stage() == PlayAuthState.Stage.IDLE && !st.isActiveResolving(28), "idle after background rejection");
        check(!st.markResolving(28), "markResolving rejected after background fail");
        check(!st.completeResolution(28), "completeResolution rejected after background fail");
    }

    private static void testQueuedActivityBlockedOnCancelAndSupersede() {
        PlayAuthState st = new PlayAuthState();
        // Case A: queued PlayAuthActivity sees cancelActive() before startIntentSenderForResult
        check(st.begin(31), "begin(31)");
        check(st.markResolving(31), "markResolving(31)");
        check(st.cancelActive() == 31, "cancelActive(31)");
        check(!st.isActiveResolving(31), "queued PlayAuthActivity(31) sees inactive after cancel");
        check(!st.completeResolution(31) && !st.failResolution(31), "no events accepted for cancelled 31");

        // Case B: queued PlayAuthActivity(40) sees supersede by new request 41 before launch
        check(st.begin(40), "begin(40)");
        check(st.markResolving(40), "markResolving(40)");
        check(st.begin(41), "begin(41) supersedes 40");
        check(!st.isActiveResolving(40), "queued PlayAuthActivity(40) sees inactive after supersede");
        check(st.activeRequestId() == 41 && st.isActiveAuthorizing(41), "41 active authorizing");
        check(!st.completeResolution(40) && !st.failResolution(40), "stale 40 callbacks dropped");
        check(st.completeDirect(41), "41 completes directly");
    }

    private static void testResolutionFailure() {
        PlayAuthState st = new PlayAuthState();
        check(st.begin(30), "begin(30)");
        check(st.markResolving(30), "markResolving(30)");
        check(st.failResolution(30), "failResolution(30)");
        check(st.stage() == PlayAuthState.Stage.IDLE, "idle after failResolution");
        check(!st.failResolution(30), "duplicate failResolution dropped");
    }

    private static void testScopeParsingAndJoining() {
        check(PlayAuthState.parseScopes(null).isEmpty(), "null scopes rejected");
        check(PlayAuthState.parseScopes("").isEmpty(), "empty scopes rejected");
        check(PlayAuthState.parseScopes("   \n\t\r\n  ").isEmpty(), "whitespace-only scopes rejected");

        List<String> parsed = PlayAuthState.parseScopes(
            "  https://www.googleapis.com/auth/drive.appdata \n\n" +
            "https://www.googleapis.com/auth/drive.appdata\r\n" +
            "  openid  "
        );
        check(
            parsed.equals(Arrays.asList("https://www.googleapis.com/auth/drive.appdata", "openid")),
            "parsed deduplicated trimmed scopes: " + parsed
        );
        check(
            PlayAuthState.joinScopes(Arrays.asList("  scope.a ", "", null, "scope.b", "scope.a"))
                .equals("scope.a\nscope.b"),
            "joinScopes trims, drops blanks, and deduplicates"
        );
        check(PlayAuthState.joinScopes(Collections.emptyList()).isEmpty(), "joinScopes empty");
    }

    private static void testErrorNormalizationAndSanitization() {
        final int CANCELED = 16;
        check(
            PlayAuthState.normalizeError(CANCELED, "16: User canceled", CANCELED).equals("cancelled"),
            "CANCELED status code maps to cancelled"
        );
        String jsonLeak = "{\"access_token\":\"ya29.secret_tok\",\"token\":\"abc123\"} Bearer secret123";
        String norm = PlayAuthState.normalizeError(7, jsonLeak, CANCELED);
        check(norm.equals("play_auth_api_error_7"), "normalizeError emits stable code only: " + norm);
        check(!norm.contains("ya29.") && !norm.contains("secret") && !norm.contains("access_token"), "zero raw leak");

        String sanitized = PlayAuthState.sanitizeErrorMessage(jsonLeak + " access_token=tok999\nline2");
        check(!sanitized.contains("secret_tok"), "quoted JSON access_token stripped: " + sanitized);
        check(!sanitized.contains("abc123"), "quoted JSON token stripped: " + sanitized);
        check(!sanitized.contains("secret123"), "bearer token stripped: " + sanitized);
        check(!sanitized.contains("ya29."), "google access token stripped: " + sanitized);
        check(!sanitized.contains("tok999"), "access_token kv stripped: " + sanitized);
        check(!sanitized.contains("\n"), "newlines stripped: " + sanitized);
    }

    private static void testTryRegisterOnceRetryAndLatch() {
        PlayAuthState st = new PlayAuthState();
        int[] calls = {0};
        check(!st.tryRegisterOnce(null), "null supplier returns false without latching");
        check(!st.tryRegisterOnce(() -> { calls[0]++; return false; }), "false return does not latch");
        check(calls[0] == 1, "first failed attempt invoked");
        check(!st.tryRegisterOnce(() -> { calls[0]++; return false; }), "retry allowed after false");
        check(calls[0] == 2, "second failed attempt invoked");
        check(st.tryRegisterOnce(() -> { calls[0]++; return true; }), "true return latches");
        check(calls[0] == 3, "third succeeding attempt invoked");
        check(st.tryRegisterOnce(() -> { calls[0]++; return false; }), "latched true skips supplier");
        check(calls[0] == 3, "supplier not invoked again after latch");
    }

    public static void main(String[] args) {
        testDirectAuthorizedAndDuplicateDrop();
        testTwoStageResolutionAndDuplicateDrop();
        testBackgroundRejectionNeverEntersResolving();
        testQueuedActivityBlockedOnCancelAndSupersede();
        testResolutionFailure();
        testScopeParsingAndJoining();
        testErrorNormalizationAndSanitization();
        testTryRegisterOnceRetryAndLatch();
        System.out.println("OK: PlayAuthStateTest passed (8/8 test groups)");
    }
}
