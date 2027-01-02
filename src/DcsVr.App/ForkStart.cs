using System.IO;
using System.Windows;
using DcsVr.Core;

namespace DcsVr.App;

/// <summary>What this modified version does at start that the official one does not (docs/FORK.md).</summary>
internal static class ForkStart
{
    [System.Runtime.InteropServices.DllImport("user32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)] private static extern IntPtr FindWindow(string? type, string title);

    /// <summary>Both versions hold the same mutex, so only one is open at a time. Says so when the open one is the
    /// official version, whose window then comes forward.</summary>
    public static void SayOfficialIsOpen()
    {
        if (FindWindow(null, Fork.OfficialTitle) != IntPtr.Zero)
            MessageBox.Show("The official DCS Control is open. Close it, then start " + Fork.DisplayName + " again.", Fork.DisplayName, MessageBoxButton.OK, MessageBoxImage.Information);
    }

    /// <summary>At the first start: offers to copy the official version's settings. Its own files are only read.</summary>
    public static void OfferOfficialSettings()
    {
        var state = ControlService.DefaultStateRoot;
        try
        {
            if (Fork.SettingsToOffer(state, Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData)) is not { } official) return;
            if (MessageBox.Show("Copy your settings and presets from the official DCS Control?\n\nIts own files stay as they are.", Fork.DisplayName, MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes)
            {
                Fork.DeclineSettings(state); return;
            }
            Fork.ImportSettings(official, state);
            AppLog.Info("Settings copied from " + official + ".");
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            AppLog.Error("Copy of the official version's settings", error);
            MessageBox.Show("The settings could not be copied:\n\n" + error.Message + "\n\nThe app starts with its defaults and asks again next time.", Fork.DisplayName, MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }
}
