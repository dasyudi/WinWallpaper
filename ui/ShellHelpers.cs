using System.Diagnostics;
using System.Runtime.InteropServices;

namespace Wallpaper.UI;

internal static class ShellHelpers
{
    private const uint FosPickFolders = 0x00000020;
    private const uint FosForceFileSystem = 0x00000040;
    private const uint FosNoChangeDir = 0x00000008;
    private const uint FosAllowMultiSelect = 0x00000200;
    private const uint FosPathMustExist = 0x00000800;
    private const uint SigdnFileSysPath = 0x80058000;
    private const int ErrorCancelled = unchecked((int)0x800704C7);

    internal static double GetWindowScale(nint hwnd)
    {
        try
        {
            var dpi = GetDpiForWindow(hwnd);
            return dpi > 0 ? dpi / 96.0 : 1.0;
        }
        catch (EntryPointNotFoundException)
        {
            return 1.0;
        }
    }

    internal static string[] PickFolders(nint owner, string title = "选择一个或多个壁纸文件夹")
    {
        var type = Type.GetTypeFromCLSID(new Guid("DC1C5A9C-E88A-4DDE-A5A1-60F82A20AEF7"), throwOnError: true)!;
        var instance = Activator.CreateInstance(type)!;
        var dialog = (IFileOpenDialog)instance;
        try
        {
            if (dialog.GetOptions(out var options) < 0) options = 0;
            options |= FosPickFolders | FosAllowMultiSelect | FosForceFileSystem | FosPathMustExist | FosNoChangeDir;
            Marshal.ThrowExceptionForHR(dialog.SetOptions(options));
            dialog.SetTitle(title);
            var hr = dialog.Show(owner);
            if (hr == ErrorCancelled) return [];
            if (hr < 0) Marshal.ThrowExceptionForHR(hr);
            Marshal.ThrowExceptionForHR(dialog.GetResults(out var items));
            if (items is null) return [];
            try
            {
                Marshal.ThrowExceptionForHR(items.GetCount(out var count));
                var results = new List<string>((int)count);
                for (uint i = 0; i < count; ++i)
                {
                    if (items.GetItemAt(i, out var item) < 0 || item is null) continue;
                    try
                    {
                        if (item.GetDisplayName(SigdnFileSysPath, out var pointer) >= 0 && pointer != 0)
                        {
                            try
                            {
                                var path = Marshal.PtrToStringUni(pointer);
                                if (!string.IsNullOrEmpty(path)) results.Add(path);
                            }
                            finally { Marshal.FreeCoTaskMem(pointer); }
                        }
                    }
                    finally { Marshal.ReleaseComObject(item); }
                }
                return results.ToArray();
            }
            finally { Marshal.ReleaseComObject(items); }
        }
        finally { Marshal.ReleaseComObject(instance); }
    }

    internal static void RevealInExplorer(string path)
    {
        if (File.Exists(path))
        {
            var pidl = ILCreateFromPathW(path);
            if (pidl != 0)
            {
                try
                {
                    var hr = SHOpenFolderAndSelectItems(pidl, 0, 0, 0);
                    if (hr >= 0) return;
                }
                finally { ILFree(pidl); }
            }
            var folder = Path.GetDirectoryName(path);
            if (!string.IsNullOrEmpty(folder) && Directory.Exists(folder))
            {
                var start = new ProcessStartInfo("explorer.exe") { UseShellExecute = true };
                start.ArgumentList.Add(folder);
                Process.Start(start);
            }
        }
        else if (Directory.Exists(path))
        {
            var start = new ProcessStartInfo("explorer.exe") { UseShellExecute = true };
            start.ArgumentList.Add(path);
            Process.Start(start);
        }
    }

    [DllImport("user32.dll")]
    private static extern uint GetDpiForWindow(nint hwnd);

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern nint ILCreateFromPathW(string path);

    [DllImport("shell32.dll")]
    private static extern int SHOpenFolderAndSelectItems(nint pidlFolder, uint count, nint children, uint flags);

    [DllImport("shell32.dll")]
    private static extern void ILFree(nint pidl);

    [ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellItem
    {
        [PreserveSig] int BindToHandler(nint pbc, in Guid bhid, in Guid riid, out nint ppv);
        [PreserveSig] int GetParent(out IShellItem ppsi);
        [PreserveSig] int GetDisplayName(uint sigdnName, out nint ppszName);
        [PreserveSig] int GetAttributes(uint sfgaoMask, out uint psfgaoAttribs);
        [PreserveSig] int Compare(IShellItem psi, uint hint, out int piOrder);
    }

    [ComImport, Guid("B63EA76D-1F85-456F-A19C-48159EFA858B"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellItemArray
    {
        [PreserveSig] int BindToHandler(nint pbc, in Guid bhid, in Guid riid, out nint ppvOut);
        [PreserveSig] int GetPropertyStore(int flags, in Guid riid, out nint ppv);
        [PreserveSig] int GetPropertyDescriptionList(nint keyType, in Guid riid, out nint ppv);
        [PreserveSig] int GetAttributes(int attribFlags, uint sfgaoMask, out uint psfgaoAttribs);
        [PreserveSig] int GetCount(out uint pdwNumItems);
        [PreserveSig] int GetItemAt(uint dwIndex, out IShellItem ppsi);
        [PreserveSig] int EnumItems(out nint ppenumShellItems);
    }

    [ComImport, Guid("D57C7288-D4AD-4768-BE02-9D969532D960"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IFileOpenDialog
    {
        [PreserveSig] int Show(nint hwndOwner);
        [PreserveSig] int SetFileTypes(uint cFileTypes, nint rgFilterSpec);
        [PreserveSig] int SetFileTypeIndex(uint iFileType);
        [PreserveSig] int GetFileTypeIndex(out uint piFileType);
        [PreserveSig] int Advise(nint pfde, out uint pdwCookie);
        [PreserveSig] int Unadvise(uint dwCookie);
        [PreserveSig] int SetOptions(uint fos);
        [PreserveSig] int GetOptions(out uint pfos);
        [PreserveSig] int SetDefaultFolder(IShellItem psi);
        [PreserveSig] int SetFolder(IShellItem psi);
        [PreserveSig] int GetFolder(out IShellItem ppsi);
        [PreserveSig] int GetCurrentSelection(out IShellItem ppsi);
        [PreserveSig] int SetFileName([MarshalAs(UnmanagedType.LPWStr)] string pszName);
        [PreserveSig] int GetFileName([MarshalAs(UnmanagedType.LPWStr)] out string pszName);
        [PreserveSig] int SetTitle([MarshalAs(UnmanagedType.LPWStr)] string pszTitle);
        [PreserveSig] int SetOkButtonLabel([MarshalAs(UnmanagedType.LPWStr)] string pszText);
        [PreserveSig] int SetFileNameLabel([MarshalAs(UnmanagedType.LPWStr)] string pszLabel);
        [PreserveSig] int GetResult(out IShellItem ppsi);
        [PreserveSig] int AddPlace(IShellItem psi, int fdap);
        [PreserveSig] int SetDefaultExtension([MarshalAs(UnmanagedType.LPWStr)] string pszDefaultExtension);
        [PreserveSig] int Close(int hr);
        [PreserveSig] int SetClientGuid(in Guid guid);
        [PreserveSig] int ClearClientData();
        [PreserveSig] int SetFilter(nint pFilter);
        [PreserveSig] int GetResults(out IShellItemArray ppenum);
        [PreserveSig] int GetSelectedItems(out IShellItemArray ppsai);
    }
}
