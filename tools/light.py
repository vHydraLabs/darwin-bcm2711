#!/usr/bin/env python3
"""Turn off what a small desktop does not need: light.py DATA [--level 1|2] [--screen pi-screen] [--check DIR_WITH_LaunchDaemons_AND_LaunchAgents]

Keeps wallpaper, Finder, Dock and Launchpad, Safari, System Settings and Terminal. DATA is a mounted Data volume (or an empty
folder, to copy from). Level 1 is what ProjectMalum measured on a Pi 5 with macOS 27; level 2 (the default) adds services of
features that are left out here. Level 2 was chosen from the job files of 15.6.1 and has not been measured. Undo: delete the two
disabled*.plist files. --screen also installs the start-up screen of user/ (its hash must be in the trust cache: tools/trust.py)."""
import argparse, datetime, os, plistlib, shutil
from pathlib import Path

DAEMONS_1 = "rapportd icloud.searchpartyd backupd coreduetd dasd peakpowermanagerd iomfb_fdr_loader lskdd fairplayd"
AGENTS_1 = """rapportd duetexpertd parsecd accessibility.axassetsd intelligenceflowd intelligenceplatformd imagent
ap.promotedcontentd ap.adprivacyd"""
# Hardware a Pi 4 does not have, servers nobody uses here, telemetry, updates, iCloud, Siri, games, phones. bluetoothd stays:
# WindowServer looks it up at start and retries without end when it is missing. mobileassetd and thermalmonitord stay up for
# good (KeepAlive) and were busy at every start in QEMU; the cmio jobs are for cameras. biometrickitd stays too: without it coreauthd
# waits in BiometricKit and keeps a core busy for minutes whenever the lock screen asks for the password (seen in QEMU).
DAEMONS_2 = """AirPlayXPCHelper AppleQEMUGuestAgent AssetCache.builtin AssetCacheLocatorService AssetCacheManagerService
AssetCacheTetheratorService CSCSupportd GameController.gamecontrollerd ManagedClient.cloudconfigurationd ManagedClient.enroll
ManagedClient.startup ODSAgent PerfPowerServices PerfPowerServicesExtended PowerUIAgent SubmitDiagInfo WirelessRadioManager
accessoryupdaterd adid airport.wps airportd analyticsd aned aneuserd aonsensed appleh13camerad appleh16camerad appleseed.fbahelperd
applessdstatistics appstored apsd attentionawarenessd audioanalyticsd avbdeviced awdd backupd-helper betaenrollmentd biomed
BluetoothUIService bosreporter boswatcher cameracaptured contextstored corekdld corercd corespeechd_system
countryd dprivacyd dspluginhelperd ecosystemanalyticsd eoshostd familycontrols filesystems.userfsd findmy.findmybeaconingd
findmymacd findmymacmessenger firmwaresyncd gamepolicyd griddatad handwritingd audio.isolated.historicalaudiod icloud.findmydeviced
idleassetsd ifdreader installcoordinationd iomfb_bics_daemon kcgend lightsoutmanagementd liquiddetectiond locationd
managedappdistributiond mbsystemadministration mbusertrampoline mdmclient.daemon.runatboot mediaremoted metadata.mds
metadata.mds.index metadata.mds.scan mobile.softwareupdated modelcatalogd modelmanagerd multiversed nand.aspcarry
nand_task_scheduler nearbyd netbiosd nfcd nfsconf nfsd oahd ospredictiond powerdatad powerexperienced remoted remotemanagementd
retimerd rtcreportingd screensharing sntpd softwareupdate_firstrun_tasks softwareupdated symptomsd-diag
systemstats.analysis systemstats.daily systemstats.microstackshot_periodic tailspind threadradiod timesync.audioclocksyncd
touchbarserver tracd triald.system ucupdate.plist usbaudiod usbctelemetryd warmd wifiFirmwareLoader wifianalyticsd wifip2pd
wifivelocityd xartstorageremoted xsan ReportCrash.Root spindump coresymbolicationd osanalytics.osanalyticshelper
XProtect.daemon.scan XProtect.daemon.scan.startup XProtect.agent.scan mobile.obliteration mobileassetd thermalmonitord thermald
cmio.registerassistantservice cmio.uvcassistantextension cmio.VDCAssistant cmio.AVCAssistant cmio.IIDCVideoAssistant
cmio.iOSScreenCaptureAssistant =org.apache.httpd =org.cups.cupsd =org.net-snmp.snmpd =org.openldap.slapd =com.vix.cron"""
AGENTS_2 = """AMPArtworkAgent AMPDeviceDiscoveryAgent AMPDevicesAgent AMPLibraryAgent AMPSystemPlayerAgent AOSHeartbeat AOSPushRelay
AddressBook.AssistantService AddressBook.SourceSync AddressBook.abd AirPlayUIAgent BTServer.le.agent BTServer.cloudpairing BiomeAgent
CallHistoryPluginHelper CallHistorySyncHelper cloudsettingssyncagent CommCenter ContextStoreAgent ExpansionSlotNotification
FamilyControlsAgent FolderActionsDispatcher GameController.gamecontrolleragentd GamePolicyAgent ManagedClientAgent.enrollagent Maps.mapssyncd
Maps.mapspushd MemorySlotNotification ModelCatalogAgent NVMeAgent nowplayingtouchui PIPAgent RapportUIAgent RemoteDesktop.agent
ReportGPURestart Safari.PasswordBreachAgent SafariBookmarksSyncAgent ScreenTimeAgent ScriptMenuApp Siri.agent SiriTTSTrainingAgent
SoftwareUpdateNotificationManager SpacesTouchBarAgent.app StatusKitAgent TMHelperAgent ThreadCommissionerService UsageTrackingAgent
accessibility.LiveTranscriptionAgent accessibility.MotionTrackingAgent accessibility.heard amp.mediasharingd amsaccountsd amsengagementd
amsondevicestoraged analyticsagent appleseed.seedusaged appleseed.seedusaged.postinstall appstoreagent appstorecomponentsd askpermissiond
assessmentagent assistant_cdmd assistant_service assistantd avatarsd betaenrollmentagent biomesyncd bird bluetoothuserd bookassetd
bookdatastored businessservicesd calaccessd ciphermld ckdiscretionaryd cloudd cloudphotod cmio.ContinuityCaptureAgent companiond
contacts.donation-agent contactsd corespeechd diagnostics_agent diagnosticspushd email.maild exchange.exchangesyncd familycircled
familynotificationd feedbackd financed findmy.findmylocateagent findmymacmessenger gamed generativeexperiencesd geoanalyticsd
geodMachServiceBridge homed homeenergyd iCloudNotificationAgent iCloudUserNotificationsd icdd icloud.findmydeviced.findmydevice-user-agent
icloud.searchpartyuseragent icloudmailagent identityservicesd imautomatichistorydeletionagent imcore.imtransferagent inputanalyticsd
intelligencecontextd intelligentroutingd itunescloudd keychainsharingmessagingd knowledge-agent knowledgeconstructiond linkd studentd
mediaanalysisd mediaremoteagent mediastream.mstreamd metadata.mdbulkimport metadata.mdflagwriter metadata.mdwrite metrickitd midiserver
milod mlhostd mlruntimed mobiletimerd naturallanguaged navd ndoagent newsd notes.exchangenotesd parentalcontrols.check parsec-fbf passd
peopled photoanalysisd photolibraryd privatecloudcomputed proactived proactiveeventtrackerd progressd
protectedcloudstorage.protectedcloudkeysyncing ptpcamerad remindd replicatord routined screensharing.agent security.cloudkeychainproxy3
security.keychain-circle-notification seserviced sharingd shazamd sidecar-display-agent sidecar-relay siriactionsd siriinferenced
siriknowledged sirittsd sociallayerd sportsd spotlightknowledged spotlightknowledged.importer spotlightknowledged.updater stickersd
storedownloadd suggestd symptomsd-diag.agent synapse.contentlinkingd syncdefaultsd telephonyutilities.callservicesd textunderstandingd
thermaltrap tipsd translationd transparencyd triald uarppersonalizationd videoconference.camera videosubscriptionsd voicebankingd voicememod
watchlistd weatherd wifi.WiFiAgent ReportCrash ReportCrash.Self spindump_agent XProtect.agent.scan.startup
cmio.LaunchCMIOUserExtensionsAgent followupd cdpd icloud.fmfd findmy.findmylocateagent.user ap.adservicesd tipsd.launcher appleaccount.agent.followup"""
# Never turn these off: the login window, the desktop or one of the six applications stops without them.
KEEP = set("""WindowServer loginwindow hidd logd syslogd notifyd configd cfprefsd.xpc.daemon cfprefsd.xpc.agent distnoted.xpc.daemon distnoted.xpc.agent
UserEventAgent-System UserEventAgent-Aqua UserEventAgent-LoginWindow opendirectoryd securityd securityd.system secd secinitd trustd trustd.agent
tccd.system tccd sandboxd MobileFileIntegrity security.syspolicy security.authhost security.agent.login security.agent CoreAuthentication.daemon
CoreAuthentication.agent coreservicesd coreservices.launchservicesd lsd coreservices.sharedfilelistd coreservices.uiagent coreservices.appleevents
runningboardd containermanagerd containermanagerd.system mobile.keybagd mobile.usermanagerd mobileactivationd mobilegestalt.xpc iconservices.iconservicesd
iconservices.iconservicesagent colorsyncd colorsync.displayservices colorsync.useragent displaypolicyd corebrightnessd powerd watchdogd kernelmanagerd diskarbitrationd fseventsd
audio.coreaudiod mDNSResponder.reloaded symptomsd nehelper nesessionmanager nsurlsessiond nsurlsessiond_privileged Dock.agent Finder SystemUIServer.agent controlcenter
WindowManager.agent wallpaper.agent talagent pboard pbs usernoted notificationcenterui.agent chronod universalaccessd fontd xtyped atsd imklaunchagent
TextInputMenuAgent keyboardservicesd FileProvider pluginkit.pkd backgroundtaskmanagementd backgroundtaskmanagement.agent systemsettingsagent accountsd akd appleaccountd
SafariLaunchAgent Safari.SafeBrowsing.Service SafariHistoryServiceAgent Spotlight quicklook.ThumbnailsAgent replayd systemstatusd""".split())
SETTINGS = {
    # Without this CoreAnimation takes an unknown chip for a new one and asks for compressed surfaces, which no CPU code can draw.
    "Library/Preferences/.GlobalPreferences.plist": {"CAEnableIOSurfaceCompression": False},
    # Blurred, see-through backgrounds and big animations are the dearest things to draw on the CPU.
    "Library/Preferences/com.apple.universalaccess.plist": {"reduceTransparency": True, "reduceMotion": True},
    "Library/Preferences/com.apple.SoftwareUpdate.plist": {"AutomaticCheckEnabled": False, "AutomaticDownload": False, "AutomaticallyInstallMacOSUpdates": False,
                                                            "CriticalUpdateInstall": False, "ConfigDataInstall": False},
}
# The default wallpaper of 15 is a video. This is its still JPEG, which the CPU can draw. Same file as ProjectMalum's wallpaper_index().
WALLPAPER = "file:///System/Library/PrivateFrameworks/SystemDesktopAppearance.framework/Resources/DefaultBackground.jpg"
def wallpaper():
    # The layout macOS 15 writes itself when a picture is chosen (System Events "set picture"): the desktop entry names the
    # file in Files and says how to fill the screen; the idle (screen saver) entry keeps the older form.
    # The Pi has no clock that keeps time: macOS can start at 1970. A choice set "in the future" was thrown away and the
    # agent went back to the video, which it cannot play: the screen was the yellow error wallpaper. So the date is 1970.
    then = datetime.datetime(1970, 1, 1, 0, 0, 1); B = lambda x: plistlib.dumps(x, fmt=plistlib.FMT_BINARY)
    def entry(choice): return {"Content": {"Choices": [dict(choice, Provider="com.apple.wallpaper.choice.image")], "Shuffle": "$null"}, "LastSet": then, "LastUse": then}
    idle = entry({"Configuration": B({"type": "imageFile", "url": {"relative": WALLPAPER}}), "Files": []})
    blue = {"components": [65 / 255, 105 / 255, 170 / 255, 1.0], "colorSpace": B("kCGColorSpaceGenericRGB")}
    desktop = entry({"Configuration": B({"backgroundColor": blue, "placement": 1}), "Files": [{"relative": WALLPAPER}]})
    return {"AllSpacesAndDisplays": {"Idle": idle, "Type": "idle"}, "Displays": {}, "Spaces": {}, "SystemDefault": {"Desktop": desktop, "Idle": idle, "Type": "individual"}}
def label(s): return s[1:] if s[0] == "=" else "com.apple." + s
def lists(level):
    r = [(DAEMONS_1 + (" " + DAEMONS_2 if level > 1 else "")).split(), (AGENTS_1 + (" " + AGENTS_2 if level > 1 else "")).split()]
    assert not KEEP & {x for l in r for x in l}, KEEP & {x for l in r for x in l}
    return [sorted(map(label, l)) for l in r]
def merge(path, new):
    # owner root:wheel (0:0), or launchd ignores the file
    d = plistlib.loads(path.read_bytes()) if path.exists() else {}; d.update(new)
    path.parent.mkdir(parents=True, exist_ok=True); path.write_bytes(plistlib.dumps(d)); path.chmod(0o644); os.geteuid() or os.chown(path, 0, 0)
def main():
    a = argparse.ArgumentParser(description=__doc__.splitlines()[0]); a.add_argument("data", type=Path)
    a.add_argument("--level", type=int, default=2, choices=(1, 2)); a.add_argument("--uid", type=int, default=501); a.add_argument("--check", type=Path); a.add_argument("--screen", type=Path); a = a.parse_args()
    daemons, agents = lists(a.level)
    if a.check:
        for kind, l in (("LaunchDaemons", daemons), ("LaunchAgents", agents)):
            real = {plistlib.loads(f.read_bytes()).get("Label") for f in (a.check / kind).iterdir() if f.exists()}
            keep = [k for k in KEEP if label(k) in real]
            print(f"{kind}: {len(real)} services, {len(set(l) & real)} turned off, {len(keep)} protected; not in this system: {sorted(set(l) - real)}")
    db = a.data / "private/var/db/com.apple.xpc.launchd"
    merge(db / "disabled.plist", dict.fromkeys(daemons, True)); merge(db / f"disabled.{a.uid}.plist", dict.fromkeys(agents, True))
    for p, v in SETTINGS.items(): merge(a.data / p, v)
    homes = [h for h in (a.data / "Users").glob("*") if (h / "Library").is_dir()] if (a.data / "Users").is_dir() else []
    for h in [a.data, *homes]:
        p = h / "Library/Application Support/com.apple.wallpaper/Store/Index.plist"; p.parent.mkdir(parents=True, exist_ok=True); p.write_bytes(plistlib.dumps(wallpaper(), fmt=plistlib.FMT_BINARY))
        if h != a.data and os.geteuid() == 0: st = h.stat(); [os.chown(q, st.st_uid, st.st_gid) for q in (p, p.parent, p.parent.parent)]
    if a.screen:
        job = "local.darwin-bcm2711.screen.plist"
        for src, dst, mode in ((a.screen, "usr/local/libexec/pi-screen", 0o755), (Path(__file__).resolve().parent.parent / "user" / job, "Library/LaunchDaemons/" + job, 0o644)):
            dst = a.data / dst; dst.parent.mkdir(parents=True, exist_ok=True); shutil.copyfile(src, dst); dst.chmod(mode); os.geteuid() or os.chown(dst, 0, 0)
if __name__ == "__main__": main()
