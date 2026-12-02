using System.Runtime.InteropServices;

namespace SecondSonLauncher.Core;

/// The graphics cards Windows knows, by name, asked through DXGI (part of Windows; no package). The
/// port matches the chosen name against the Vulkan card names (--gpu_name: the card whose name holds
/// that text), which are the same names for the cards of NVIDIA, AMD and Intel.
public static class GpuList
{
    /// Each card's name once, in Windows' order (the first one shows the main screen); Windows'
    /// own drawing-without-a-card adapter is left out. Empty when DXGI cannot be asked.
    public static IReadOnlyList<string> Names()
    {
        var names = new List<string>();
        try
        {
            var factoryId = typeof(IDxgiFactory1).GUID;
            if (CreateDXGIFactory1(ref factoryId, out var factoryObject) != 0 || factoryObject is not IDxgiFactory1 factory)
                return names;
            try
            {
                for (uint i = 0; factory.EnumAdapters1(i, out var adapter) == 0; ++i)
                {
                    try
                    {
                        if (adapter.GetDesc1(out var desc) != 0)
                            continue;
                        const uint softwareAdapter = 2; // DXGI_ADAPTER_FLAG_SOFTWARE
                        var name = desc.Description.Trim();
                        if ((desc.Flags & softwareAdapter) == 0 && name.Length > 0 && !names.Contains(name))
                            names.Add(name);
                    }
                    finally
                    {
                        Marshal.ReleaseComObject(adapter);
                    }
                }
            }
            finally
            {
                Marshal.ReleaseComObject(factory);
            }
        }
        catch (Exception e) when (e is COMException or DllNotFoundException or EntryPointNotFoundException or InvalidCastException)
        {
        }
        return names;
    }

    [DllImport("dxgi.dll")]
    static extern int CreateDXGIFactory1(ref Guid riid, [MarshalAs(UnmanagedType.Interface)] out object factory);

    // DXGI_ADAPTER_DESC1, as dxgi.h lays it out.
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct AdapterDesc1
    {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
        public string Description;
        public uint VendorId;
        public uint DeviceId;
        public uint SubSysId;
        public uint Revision;
        public nuint DedicatedVideoMemory;
        public nuint DedicatedSystemMemory;
        public nuint SharedSystemMemory;
        public uint AdapterLuidLow;
        public int AdapterLuidHigh;
        public uint Flags;
    }

    // The interfaces list every method in dxgi.h's order (the slots must line up); only the ones
    // called here have their real parameters.
    [ComImport, Guid("770aae78-f26f-4dba-a829-253c83d1b387"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDxgiFactory1
    {
        void SetPrivateData();          // IDXGIObject
        void SetPrivateDataInterface();
        void GetPrivateData();
        void GetParent();
        void EnumAdapters();            // IDXGIFactory
        void MakeWindowAssociation();
        void GetWindowAssociation();
        void CreateSwapChain();
        void CreateSoftwareAdapter();
        [PreserveSig]
        int EnumAdapters1(uint index, out IDxgiAdapter1 adapter); // IDXGIFactory1
        void IsCurrent();
    }

    [ComImport, Guid("29038f61-3839-4626-91fd-086879011a05"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDxgiAdapter1
    {
        void SetPrivateData();          // IDXGIObject
        void SetPrivateDataInterface();
        void GetPrivateData();
        void GetParent();
        void EnumOutputs();             // IDXGIAdapter
        void GetDesc();
        void CheckInterfaceSupport();
        [PreserveSig]
        int GetDesc1(out AdapterDesc1 desc); // IDXGIAdapter1
    }
}
