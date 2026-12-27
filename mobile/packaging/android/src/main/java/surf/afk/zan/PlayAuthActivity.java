package surf.afk.zan;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.IntentSender;
import android.os.Build;
import android.os.Bundle;
import com.google.android.gms.auth.api.identity.AuthorizationResult;
import com.google.android.gms.auth.api.identity.Identity;

/** Translucent helper activity for Play Services PendingIntent resolution. */
public final class PlayAuthActivity extends Activity {
    private static final int REQ_CODE_PLAY_AUTH = 0x5A01;
    private static final String EXTRA_REQUEST_ID = "surf.afk.zan.play_auth.REQUEST_ID";
    private static final String EXTRA_PENDING_INTENT = "surf.afk.zan.play_auth.PENDING_INTENT";
    private static final String STATE_LAUNCHED = "surf.afk.zan.play_auth.LAUNCHED";
    private static final String STATE_DELIVERED = "surf.afk.zan.play_auth.DELIVERED";

    private int requestId = 0;
    private boolean resolutionLaunched = false;
    private boolean terminalDelivered = false;

    static Intent createIntent(Context context, int requestId, PendingIntent pendingIntent) {
        Intent intent = new Intent(context, PlayAuthActivity.class);
        intent.addFlags(Intent.FLAG_ACTIVITY_NO_ANIMATION);
        intent.putExtra(EXTRA_REQUEST_ID, requestId);
        intent.putExtra(EXTRA_PENDING_INTENT, pendingIntent);
        return intent;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Intent intent = getIntent();
        requestId = intent != null ? intent.getIntExtra(EXTRA_REQUEST_ID, 0) : 0;
        if (savedInstanceState != null) {
            resolutionLaunched = savedInstanceState.getBoolean(STATE_LAUNCHED, false);
            terminalDelivered = savedInstanceState.getBoolean(STATE_DELIVERED, false);
        }
        if (requestId <= 0 || terminalDelivered) { finishNoAnim(); return; }
        if (!resolutionLaunched) {
            if (!PlayAuthBridge.isResolutionActive(requestId)) {
                terminalDelivered = true;
                finishNoAnim();
                return;
            }
            PendingIntent pendingIntent = extractPendingIntent(intent);
            if (pendingIntent == null) { deliverFailure("missing_resolution_intent"); finishNoAnim(); return; }
            resolutionLaunched = true;
            try {
                startIntentSenderForResult(pendingIntent.getIntentSender(), REQ_CODE_PLAY_AUTH, null, 0, 0, 0);
                PlayAuthBridge.notifyResolutionLaunched(requestId);
            } catch (IntentSender.SendIntentException | RuntimeException e) {
                deliverFailure(PlayAuthBridge.formatThrowableError(e, "resolution_launch_failed"));
                finishNoAnim();
            }
        }
    }

    @Override
    protected void onSaveInstanceState(Bundle outState) {
        super.onSaveInstanceState(outState);
        outState.putBoolean(STATE_LAUNCHED, resolutionLaunched);
        outState.putBoolean(STATE_DELIVERED, terminalDelivered);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_CODE_PLAY_AUTH) return;
        if (terminalDelivered) { finishNoAnim(); return; }
        if (resultCode == RESULT_CANCELED) { deliverFailure("cancelled"); finishNoAnim(); return; }
        try {
            AuthorizationResult result = Identity.getAuthorizationClient(this).getAuthorizationResultFromIntent(data);
            if (result == null) {
                deliverFailure("empty_authorization_result");
            } else {
                String token = result.getAccessToken();
                String scopes = PlayAuthBridge.extractGrantedScopes(result);
                String account = PlayAuthBridge.extractAccountKey(result);
                terminalDelivered = true;
                PlayAuthBridge.onResolutionCompleted(requestId, token, scopes, account);
            }
        } catch (Throwable t) {
            deliverFailure(PlayAuthBridge.formatThrowableError(t, "play_auth_resolution_failed"));
        }
        finishNoAnim();
    }

    @Override
    protected void onDestroy() {
        if (isFinishing() && !terminalDelivered && requestId > 0) deliverFailure("cancelled");
        super.onDestroy();
    }

    private void deliverFailure(String hostError) {
        if (terminalDelivered) return;
        terminalDelivered = true;
        if (requestId > 0) PlayAuthBridge.onResolutionFailed(requestId, hostError);
    }

    @SuppressWarnings("deprecation")
    private static PendingIntent extractPendingIntent(Intent intent) {
        if (intent == null) return null;
        return Build.VERSION.SDK_INT >= 33
            ? intent.getParcelableExtra(EXTRA_PENDING_INTENT, PendingIntent.class)
            : intent.getParcelableExtra(EXTRA_PENDING_INTENT);
    }

    @SuppressWarnings("deprecation")
    private void finishNoAnim() {
        finish();
        overridePendingTransition(0, 0);
    }
}
