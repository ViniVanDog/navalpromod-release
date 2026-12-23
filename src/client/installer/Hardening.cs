using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using System.Security.AccessControl;
using System.Security.Principal;

namespace Promod.Installer;

// Who may change the Promod copy. A new copy's folder drops its inherited
// permissions and grants full control to the installing user, SYSTEM and the
// Administrators only; what is made in it inherits that. Hard links to the Steam files keep the Steam
// files' own permissions (one file, two names), so code files are never
// linked (Clone.MustCopy). A parent folder others may change is warned about
// (WarnAboutParent); one the installer makes is limited to changes by the
// same three.
internal static class Hardening
{
    // A new copy (its staging folder, still empty).
    public static void Protect(string folder)
    {
        if (!OperatingSystem.IsWindows()) return;
        try
        {
            ProtectFolder(folder);
            Console.WriteLine("Only you, SYSTEM and the Administrators may change " + folder + ".");
        }
        catch (SystemException error)   // access denied, a file system without ACLs, ...
        {
            Warn("Could not limit who may change " + folder + " (" + error.Message + "), so other accounts on this PC may be able to change the Promod copy. "
                 + "Install it on an NTFS drive, or with --target in a folder of your own.", error.Message);
        }
    }

    // A copy that already exists (made by this or an older installer). Its
    // code files still linked to Steam's become its own (Clone.UnshareCode).
    // Then every folder in it, and every file not shared with Steam's folder,
    // is limited like a new copy, one entry at a time: setting a folder's
    // permissions the usual way also rewrites the inherited permissions of
    // everything below it, and that would change the Steam files the copy
    // shares (one file, two names). The shared files keep Steam's permissions.
    public static void ProtectExisting(string target)
    {
        if (!OperatingSystem.IsWindows()) return;
        try
        {
            int unshared = Clone.UnshareCode(target);
            if (unshared > 0) Console.WriteLine(unshared + " game code files that were shared with Steam's folder are now the copy's own.");
            ISet<string> shared = Clone.SharedFiles(target);
            byte[] folderRules = Rules(folder: true), fileRules = Rules(folder: false);
            int failed = 0;
            failed += SetHere(target, folderRules) ? 0 : 1;
            var options = new EnumerationOptions { RecurseSubdirectories = true, AttributesToSkip = FileAttributes.ReparsePoint, IgnoreInaccessible = false };
            foreach (string folder in Directory.EnumerateDirectories(target, "*", options))
                failed += SetHere(folder, folderRules) ? 0 : 1;
            foreach (string file in Directory.EnumerateFiles(target, "*", options))
                if (!shared.Contains(Path.GetRelativePath(target, file).Replace('\\', '/')))
                    failed += SetHere(file, fileRules) ? 0 : 1;
            if (failed > 0)
                Warn("Could not limit who may change " + failed + " files or folders in " + target + ", so other accounts on this PC may be able to change them. "
                     + "A fresh install with --target in a new folder of your own limits all of it.", failed + " files");
            else
                Console.WriteLine("Only you, SYSTEM and the Administrators may change " + target + " (files shared with Steam keep Steam's permissions).");
        }
        catch (SystemException error)   // access denied, a file system without ACLs, ...
        {
            Warn("Could not limit who may change the copy's files (" + error.Message + "), so other accounts on this PC may be able to change them. "
                 + "A fresh install with --target in a new folder of your own avoids this.", error.Message);
        }
    }

    // Full control for the user, SYSTEM and the Administrators, nothing
    // inherited; a folder's rules are inherited by what is made in it later.
    [SupportedOSPlatform("windows")]
    private static byte[] Rules(bool folder)
    {
        if (folder)
        {
            var security = new DirectorySecurity();
            security.SetAccessRuleProtection(true, false);
            foreach (SecurityIdentifier owner in Owners())
                security.AddAccessRule(new FileSystemAccessRule(owner, FileSystemRights.FullControl,
                    InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit, PropagationFlags.None, AccessControlType.Allow));
            return security.GetSecurityDescriptorBinaryForm();
        }
        var file = new FileSecurity();
        file.SetAccessRuleProtection(true, false);
        foreach (SecurityIdentifier owner in Owners())
            file.AddAccessRule(new FileSystemAccessRule(owner, FileSystemRights.FullControl, AccessControlType.Allow));
        return file.GetSecurityDescriptorBinaryForm();
    }

    // SetFileSecurity changes this one entry only; nothing below it.
    private static bool SetHere(string path, byte[] rules) => SetFileSecurityW(path, DaclSecurityInformation, rules);

    private const uint DaclSecurityInformation = 0x4;

    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true, EntryPoint = "SetFileSecurityW")]
    private static extern bool SetFileSecurityW(string fileName, uint securityInformation, byte[] securityDescriptor);

    // When the copy's parent folder lets other accounts create, rename or
    // delete in it (as a folder at a drive's root does), a warning is
    // shown; the install goes on.
    public static void WarnAboutParent(string target)
    {
        if (!OperatingSystem.IsWindows()) return;
        string? parent = Path.GetDirectoryName(Path.GetFullPath(target).TrimEnd('\\'));
        if (parent == null) return;
        try
        {
            if (!Directory.Exists(parent))
            {
                Directory.CreateDirectory(parent);
                ProtectParent(parent);   // made here: others may look, not change
                return;
            }
            List<string> others = OthersWhoMayChange(parent);
            if (others.Count > 0)
                Screen.Warn(parent + " lets " + string.Join(", ", others) + " add or remove folders in it, so another account on this PC could swap the Promod copy. "
                     + "If others use this PC, install with --target in a folder of your own (for example under your user folder).", Texts.T("open_folder", parent));
        }
        catch (SystemException error)
        {
            Warn("Could not check who may change " + parent + " (" + error.Message + ").", error.Message);
        }
    }

    private static void Warn(string message, string reason) => Screen.Warn(message, Texts.T("unprotected", reason));

    [SupportedOSPlatform("windows")]
    private static void ProtectParent(string folder)
    {
        var security = new DirectorySecurity();
        security.SetAccessRuleProtection(true, false);
        foreach (SecurityIdentifier owner in Owners())
            security.AddAccessRule(new FileSystemAccessRule(owner, FileSystemRights.FullControl,
                InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit, PropagationFlags.None, AccessControlType.Allow));
        security.AddAccessRule(new FileSystemAccessRule(new SecurityIdentifier(WellKnownSidType.BuiltinUsersSid, null),
            FileSystemRights.ReadAndExecute, InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit, PropagationFlags.None,
            AccessControlType.Allow));
        new DirectoryInfo(folder).SetAccessControl(security);
    }

    // Accounts and groups, other than the user, SYSTEM, the Administrators and
    // TrustedInstaller, allowed to add, rename or delete entries in the folder.
    [SupportedOSPlatform("windows")]
    private static List<string> OthersWhoMayChange(string folder)
    {
        const FileSystemRights changes = FileSystemRights.CreateFiles | FileSystemRights.CreateDirectories | FileSystemRights.Delete
            | FileSystemRights.DeleteSubdirectoriesAndFiles | FileSystemRights.ChangePermissions | FileSystemRights.TakeOwnership;
        var trusted = new HashSet<SecurityIdentifier>(Owners());
        var others = new List<string>();
        DirectorySecurity security = new DirectoryInfo(folder).GetAccessControl();
        foreach (FileSystemAccessRule rule in security.GetAccessRules(true, true, typeof(SecurityIdentifier)))
        {
            if (rule.AccessControlType != AccessControlType.Allow || (rule.FileSystemRights & changes) == 0) continue;
            if ((rule.PropagationFlags & PropagationFlags.InheritOnly) != 0) continue;   // for what is inside, not the folder itself
            var sid = (SecurityIdentifier)rule.IdentityReference;
            if (trusted.Contains(sid) || sid.Value == "S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464") continue;   // TrustedInstaller
            string name;
            try { name = sid.Translate(typeof(NTAccount)).Value; }
            catch (IdentityNotMappedException) { name = sid.Value; }
            if (!others.Contains(name)) others.Add(name);
        }
        return others;
    }

    [SupportedOSPlatform("windows")]
    private static SecurityIdentifier[] Owners()
    {
        SecurityIdentifier user = WindowsIdentity.GetCurrent().User ?? throw new InvalidOperationException("no current Windows user");
        return new[]
        {
            user,
            new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null),
            new SecurityIdentifier(WellKnownSidType.BuiltinAdministratorsSid, null),
        };
    }

    [SupportedOSPlatform("windows")]
    private static void ProtectFolder(string folder)
    {
        var security = new DirectorySecurity();
        security.SetAccessRuleProtection(true, false);   // inherited permissions removed, not copied
        foreach (SecurityIdentifier owner in Owners())
            security.AddAccessRule(new FileSystemAccessRule(owner, FileSystemRights.FullControl,
                InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit, PropagationFlags.None, AccessControlType.Allow));
        new DirectoryInfo(folder).SetAccessControl(security);
    }
}
