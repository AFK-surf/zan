package surf.afk.zan;

import android.app.Activity;
import android.app.Application;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;
import dev.invar.MainActivity;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Registers PlayAuthBridge JNI refs after MainActivity initializes libinvar_android,
 * avoiding eager System.loadLibrary during ContentProvider.onCreate before Os.setenv.
 */
public final class PlayAuthInitProvider extends ContentProvider {
    private static final String TAG = "ZanPlayAuthInit";

    @Override
    public boolean onCreate() {
        Context ctx = getContext();
        Context appCtx = ctx != null ? ctx.getApplicationContext() : null;
        if (appCtx instanceof Application) {
            final Application app = (Application) appCtx;
            final AtomicBoolean done = new AtomicBoolean(false);
            app.registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
                private void maybeRegister(Activity activity) {
                    if (done.get() || !(activity instanceof MainActivity)) return;
                    if (PlayAuthBridge.tryRegisterNative() && done.compareAndSet(false, true)) {
                        app.unregisterActivityLifecycleCallbacks(this);
                        Log.i(TAG, "PlayAuthBridge native registration succeeded");
                    }
                }

                @Override public void onActivityCreated(Activity a, Bundle b) {}
                @Override public void onActivityPostCreated(Activity a, Bundle b) { maybeRegister(a); }
                @Override public void onActivityStarted(Activity a) {}
                @Override public void onActivityResumed(Activity a) { maybeRegister(a); }
                @Override public void onActivityPaused(Activity a) {}
                @Override public void onActivityStopped(Activity a) {}
                @Override public void onActivitySaveInstanceState(Activity a, Bundle b) {}
                @Override public void onActivityDestroyed(Activity a) {}
            });
        }
        return true;
    }

    @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) { return null; }
    @Override public String getType(Uri u) { return null; }
    @Override public Uri insert(Uri u, ContentValues v) { return null; }
    @Override public int delete(Uri u, String s, String[] a) { return 0; }
    @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
}
