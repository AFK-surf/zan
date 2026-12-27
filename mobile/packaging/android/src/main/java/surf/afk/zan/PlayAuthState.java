package surf.afk.zan;

import java.util.ArrayList;
import java.util.Collection;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.BooleanSupplier;
import java.util.regex.Pattern;

/** Pure Java state machine & sanitization helpers for Android Play AuthorizationClient. */
public final class PlayAuthState {
    public enum Stage { IDLE, AUTHORIZING, RESOLVING }

    private static final int MAX_ERROR_LEN = 160;
    private static final Pattern BEARER_PATTERN = Pattern.compile("(?i)bearer\\s+[A-Za-z0-9._~+/=-]+");
    private static final Pattern GOOGLE_TOKEN_PATTERN = Pattern.compile("ya29\\.[A-Za-z0-9._~+/=-]+");
    private static final Pattern JSON_TOKEN_KV_PATTERN =
        Pattern.compile("(?i)\"(access_token|id_token|refresh_token|token)\"\\s*:\\s*\"[^\"]*\"");
    private static final Pattern TOKEN_KV_PATTERN =
        Pattern.compile("(?i)(access_token|id_token|refresh_token|token)\\s*[:=]\\s*[^\\s,;]+");

    private int activeRequestId = 0;
    private Stage stage = Stage.IDLE;
    private final AtomicBoolean nativeRegistered = new AtomicBoolean(false);

    /** Latches true only after registerFn succeeds; false keeps retries open. */
    public boolean tryRegisterOnce(BooleanSupplier registerFn) {
        if (nativeRegistered.get()) return true;
        if (registerFn == null) return false;
        if (registerFn.getAsBoolean()) {
            nativeRegistered.set(true);
            return true;
        }
        return false;
    }

    public synchronized boolean begin(int requestId) {
        if (requestId <= 0) return false;
        activeRequestId = requestId;
        stage = Stage.AUTHORIZING;
        return true;
    }

    public synchronized boolean isActiveAuthorizing(int requestId) {
        return requestId > 0 && activeRequestId == requestId && stage == Stage.AUTHORIZING;
    }

    public synchronized boolean isActiveResolving(int requestId) {
        return requestId > 0 && activeRequestId == requestId && stage == Stage.RESOLVING;
    }

    public synchronized int activeRequestId() { return activeRequestId; }

    public synchronized Stage stage() { return stage; }

    public synchronized boolean markResolving(int requestId) {
        if (requestId <= 0 || activeRequestId != requestId || stage != Stage.AUTHORIZING) return false;
        stage = Stage.RESOLVING;
        return true;
    }

    private boolean finishIfStage(int requestId, Stage expected) {
        if (requestId <= 0 || activeRequestId != requestId || stage != expected) return false;
        activeRequestId = 0;
        stage = Stage.IDLE;
        return true;
    }

    public synchronized boolean completeDirect(int requestId) { return finishIfStage(requestId, Stage.AUTHORIZING); }

    public synchronized boolean completeResolution(int requestId) { return finishIfStage(requestId, Stage.RESOLVING); }

    public synchronized boolean failAuthorizing(int requestId) { return finishIfStage(requestId, Stage.AUTHORIZING); }

    public synchronized boolean failResolution(int requestId) { return finishIfStage(requestId, Stage.RESOLVING); }

    public synchronized int cancelActive() {
        int prev = activeRequestId;
        activeRequestId = 0;
        stage = Stage.IDLE;
        return prev;
    }

    public static List<String> parseScopes(String scopesNewline) {
        List<String> out = new ArrayList<>();
        if (scopesNewline == null || scopesNewline.isEmpty()) return out;
        Set<String> seen = new LinkedHashSet<>();
        for (String part : scopesNewline.split("[\\r\\n]+")) {
            if (part == null) continue;
            String trimmed = part.trim();
            if (!trimmed.isEmpty() && seen.add(trimmed)) out.add(trimmed);
        }
        return out;
    }

    public static String joinScopes(Collection<String> scopes) {
        if (scopes == null || scopes.isEmpty()) return "";
        Set<String> seen = new LinkedHashSet<>();
        StringBuilder sb = new StringBuilder();
        for (String s : scopes) {
            if (s == null) continue;
            String trimmed = s.trim();
            if (!trimmed.isEmpty() && seen.add(trimmed)) {
                if (sb.length() > 0) sb.append('\n');
                sb.append(trimmed);
            }
        }
        return sb.toString();
    }

    /** Maps Play ApiException status codes to stable ASCII codes without leaking raw messages. */
    public static String normalizeError(int statusCode, String ignoredMessage, int canceledStatusCode) {
        if (statusCode == canceledStatusCode) return "cancelled";
        return "play_auth_api_error_" + statusCode;
    }

    public static String sanitizeErrorMessage(String raw) {
        if (raw == null) return "";
        String cleaned = raw.replace('\r', ' ').replace('\n', ' ').trim();
        if (cleaned.isEmpty()) return "";
        cleaned = BEARER_PATTERN.matcher(cleaned).replaceAll("Bearer [redacted]");
        cleaned = GOOGLE_TOKEN_PATTERN.matcher(cleaned).replaceAll("[redacted]");
        cleaned = JSON_TOKEN_KV_PATTERN.matcher(cleaned).replaceAll("\"$1\":\"[redacted]\"");
        cleaned = TOKEN_KV_PATTERN.matcher(cleaned).replaceAll("$1=[redacted]");
        cleaned = cleaned.replaceAll("\\s+", " ").trim();
        return cleaned.length() > MAX_ERROR_LEN ? cleaned.substring(0, MAX_ERROR_LEN) : cleaned;
    }
}
