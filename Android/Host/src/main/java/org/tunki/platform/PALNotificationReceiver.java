package org.tunki.platform;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
public final class PALNotificationReceiver extends BroadcastReceiver {
    @Override public void onReceive(Context context, Intent intent) { PALHost.emit("desktop.notificationClosed", "identifier", intent.getStringExtra("identifier")); }
}
