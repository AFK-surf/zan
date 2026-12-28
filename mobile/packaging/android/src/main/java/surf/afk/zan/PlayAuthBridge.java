package surf.afk.zan;

import android.app.PendingIntent;
import com.google.android.gms.auth.api.identity.AuthorizationRequest;
import com.google.android.gms.auth.api.identity.AuthorizationResult;
import com.google.android.gms.auth.api.identity.Identity;
import com.google.android.gms.auth.api.signin.GoogleSignInAccount;
import com.google.android.gms.common.api.ApiException;
import com.google.android.gms.common.api.CommonStatusCodes;
import com.google.android.gms.common.api.Scope;
import dev.invar.Host;
import dev.invar.MainActivity;
import java.util.ArrayList;
import java.util.List;

/** Downstream JNI bridge for Android Google Play Services AuthorizationClient. */
public final class PlayAuthBridge {
    static final int KIND_DIRECT_AUTHORIZED = 1;
    static final int KIND_RESOLUTION_REQUIRED = 2;
    static final int KIND_RESOLUTION_COMPLETED = 3;
    static final int KIND_FAILED = 4;

    private static final PlayAuthState STATE = new PlayAuthState();

    private PlayAuthBridge() {}

    public static native boolean nativeRegister();

    private static native void nativeOnEvent(
        int requestId, int kind, String accessToken, String scopesNewline, String accountKey, String hostError
    );

    /** Attempts one-time JNI registration without loading libinvar_android eagerly. */
    static boolean tryRegisterNative() {
        return STATE.tryRegisterOnce(() -> {
            try {
                return nativeRegister();
            } catch (UnsatisfiedLinkError e) {
                return false;
            }
        });
    }

    public static String start(int requestId, String scopesNewline) {
        if (requestId <= 0) return "invalid_request_id";
        List<String> scopeStrings = PlayAuthState.parseScopes(scopesNewline);
        if (scopeStrings.isEmpty()) return "missing_scopes";
        MainActivity activity = Host.activity();
        if (activity == null || activity.isFinishing() || activity.isDestroyed()) return "activity_unavailable";

        List<Scope> gmsScopes = new ArrayList<>(scopeStrings.size());
        for (String s : scopeStrings) gmsScopes.add(new Scope(s));
        if (!STATE.begin(requestId)) return "invalid_request_id";

        activity.runOnUiThread(() -> {
            if (!STATE.isActiveAuthorizing(requestId)) return;
            if (activity.isFinishing() || activity.isDestroyed()) {
                if (STATE.failAuthorizing(requestId)) emitEvent(requestId, KIND_FAILED, "", "", "", "activity_unavailable");
                return;
            }
            try {
                AuthorizationRequest request = AuthorizationRequest.builder().setRequestedScopes(gmsScopes).build();
                Identity.getAuthorizationClient(activity).authorize(request)
                    .addOnSuccessListener(result -> handleAuthorizeSuccess(requestId, result))
                    .addOnFailureListener(e -> {
                        if (STATE.failAuthorizing(requestId)) {
                            emitEvent(requestId, KIND_FAILED, "", "", "", formatThrowableError(e, "play_auth_failed"));
                        }
                    })
                    .addOnCanceledListener(() -> {
                        if (STATE.failAuthorizing(requestId)) emitEvent(requestId, KIND_FAILED, "", "", "", "cancelled");
                    });
            } catch (Throwable t) {
                if (STATE.failAuthorizing(requestId)) {
                    emitEvent(requestId, KIND_FAILED, "", "", "", formatThrowableError(t, "play_auth_start_failed"));
                }
            }
        });
        return "";
    }

    public static void cancelActive() { STATE.cancelActive(); }

    static boolean isResolutionActive(int requestId) { return STATE.isActiveResolving(requestId); }

    static void notifyResolutionLaunched(int requestId) {
        if (!STATE.isActiveResolving(requestId)) return;
        emitEvent(requestId, KIND_RESOLUTION_REQUIRED, "", "", "", "");
    }

    static void onResolutionCompleted(int requestId, String accessToken, String scopesNewline, String accountKey) {
        if (!STATE.completeResolution(requestId)) return;
        emitEvent(requestId, KIND_RESOLUTION_COMPLETED, nonNull(accessToken), nonNull(scopesNewline), nonNull(accountKey), "");
    }

    static void onResolutionFailed(int requestId, String hostError) {
        if (!STATE.failResolution(requestId)) return;
        String err = (hostError == null || hostError.isEmpty()) ? "play_auth_resolution_failed" : hostError;
        emitEvent(requestId, KIND_FAILED, "", "", "", err);
    }

    static String extractGrantedScopes(AuthorizationResult result) {
        return result == null ? "" : PlayAuthState.joinScopes(result.getGrantedScopes());
    }

    static String extractAccountKey(AuthorizationResult result) {
        if (result == null) return "";
        GoogleSignInAccount acct = result.toGoogleSignInAccount();
        return (acct != null && acct.getEmail() != null) ? acct.getEmail().trim() : "";
    }

    /** Emits only stable ASCII error codes across JNI; never leaks raw exception text. */
    static String formatThrowableError(Throwable t, String fallback) {
        if (t instanceof ApiException) {
            ApiException apiEx = (ApiException) t;
            return PlayAuthState.normalizeError(apiEx.getStatusCode(), null, CommonStatusCodes.CANCELED);
        }
        return (fallback == null || fallback.isEmpty()) ? "play_auth_failed" : fallback;
    }

    private static void handleAuthorizeSuccess(int requestId, AuthorizationResult result) {
        if (!STATE.isActiveAuthorizing(requestId)) return;
        if (result == null) {
            if (STATE.failAuthorizing(requestId)) emitEvent(requestId, KIND_FAILED, "", "", "", "empty_authorization_result");
            return;
        }
        if (result.hasResolution()) {
            PendingIntent pendingIntent = result.getPendingIntent();
            if (pendingIntent == null) {
                if (STATE.failAuthorizing(requestId)) emitEvent(requestId, KIND_FAILED, "", "", "", "missing_resolution_intent");
                return;
            }
            MainActivity target = Host.activity();
            if (target == null || target.isFinishing() || target.isDestroyed() || !Host.isResumed()) {
                if (STATE.failAuthorizing(requestId)) emitEvent(requestId, KIND_FAILED, "", "", "", "activity_not_foreground");
                return;
            }
            if (!STATE.markResolving(requestId)) return;
            try {
                target.startActivity(PlayAuthActivity.createIntent(target, requestId, pendingIntent));
            } catch (Throwable t) {
                if (STATE.failResolution(requestId)) {
                    emitEvent(requestId, KIND_FAILED, "", "", "", formatThrowableError(t, "resolution_launch_failed"));
                }
            }
            return;
        }
        final String token;
        final String scopes;
        final String account;
        try {
            token = nonNull(result.getAccessToken());
            scopes = extractGrantedScopes(result);
            account = extractAccountKey(result);
        } catch (Throwable t) {
            if (STATE.failAuthorizing(requestId)) {
                emitEvent(requestId, KIND_FAILED, "", "", "", formatThrowableError(t, "play_auth_result_read_failed"));
            }
            return;
        }
        if (!STATE.completeDirect(requestId)) return;
        emitEvent(requestId, KIND_DIRECT_AUTHORIZED, token, scopes, account, "");
    }

    private static void emitEvent(
        int requestId, int kind, String accessToken, String scopesNewline, String accountKey, String hostError
    ) {
        try {
            nativeOnEvent(requestId, kind, nonNull(accessToken), nonNull(scopesNewline), nonNull(accountKey), nonNull(hostError));
        } catch (UnsatisfiedLinkError ignored) {}
    }

    private static String nonNull(String s) { return s == null ? "" : s; }
}
