#pragma once

#include "../i18n/translator.h"
#include "../ipc/service.h"
#include "../tsf/pipeclient.h"
#undef GetCurrentTime
#include <atomic>
#include <functional>
#include <memory>
#include <vector>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.h>

namespace fcitx {
bool settingsServiceStopping();
class SettingsWindow : public std::enable_shared_from_this<SettingsWindow> {
  public:
    ~SettingsWindow();
    bool open(std::function<void()> onClosed = {});

  private:
    void prepareClose();
    void closeWindow(const char *reason);
    void clearAddWindow();
    void closeAddWindow();
    winrt::fire_and_forget transfer(bool save);
    winrt::fire_and_forget chooseMethod();
    winrt::fire_and_forget chooseGlobal();
    winrt::Windows::Foundation::IAsyncOperation<bool> resolveDraft();
    winrt::Windows::Foundation::IAsyncOperation<bool> loadGlobal();
    winrt::Windows::Foundation::IAsyncOperation<bool> saveGlobal();
    void renderGlobal();
    void renderChttrans();
    void updateChttransEngineState();
    std::vector<ipc::ConfigValue> chttransDraft() const;
    bool chttransDirty() const;
    void renderShortcuts();
    ipc::GlobalSettings globalDraft() const;
    winrt::Microsoft::UI::Xaml::Controls::StackPanel
    shortcutEditor(winrt::Microsoft::UI::Xaml::Controls::TextBox text,
                   const std::wstring &label, const std::string &id);
    std::wstring tr(const char *context, const char *english) const;
    std::wstring errorText(ipc::SettingsError error) const;
    void translateStatic();
    void openAddWindow();
    void renderAddCandidates();
    winrt::fire_and_forget changeSelection(int action);
    winrt::Windows::Foundation::IAsyncOperation<bool> saveConfig();
    winrt::Windows::Foundation::IAsyncOperation<bool>
    loadConfig(const std::string &id);
    std::vector<ipc::ConfigValue> configValues() const;
    void renderConfig();
    winrt::fire_and_forget
    recordShortcut(winrt::Microsoft::UI::Xaml::Controls::TextBox text,
                   std::wstring label);
    void renderMethods(const std::string &selected = {});
    winrt::fire_and_forget
    loadIcon(winrt::weak_ref<winrt::Microsoft::UI::Xaml::Controls::Image> image,
             winrt::weak_ref<winrt::Microsoft::UI::Xaml::Controls::TextBlock>
                 fallback,
             std::string path);
    const ipc::InputMethodInfo *method(const std::string &id) const;
    bool isMethodEnabled(const std::string &id) const;
    winrt::fire_and_forget refreshDictionaries();
    winrt::fire_and_forget openDictionaryFolder();
    winrt::fire_and_forget refreshPlugins();
    winrt::fire_and_forget openPluginFolder();
    winrt::fire_and_forget refreshSkins(bool force = false);
    winrt::fire_and_forget openSkinFolder();
    void updateSkinModeVisibility();
    void renderSkinList();
    winrt::fire_and_forget refreshLogStatus(bool openFolder = false);
    void busy(bool enabled);
    winrt::Microsoft::UI::Xaml::Window window_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ListView methods_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel options_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock heading_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock methodsHeading_{nullptr},
        globalSettingsText_{nullptr}, languageLabel_{nullptr},
        candidateLayoutLabel_{nullptr}, openPluginFolderText_{nullptr},
        detailedLoggingLabel_{nullptr}, loggingPrivacy_{nullptr},
        logFolderLabel_{nullptr}, openLogFolderText_{nullptr},
        logStatistics_{nullptr}, dictionaryFolderText_{nullptr},
        skinRenderModeLabel_{nullptr}, skinRenderModeHint_{nullptr},
        skinModeSummary_{nullptr}, currentSkinInfo_{nullptr},
        skinRuntimeStatus_{nullptr}, openSkinFolderText_{nullptr},
        refreshSkinsText_{nullptr}, skinDirectory_{nullptr},
        skinStatus_{nullptr}, chttransHeading_{nullptr},
        chttransEngineLabel_{nullptr}, chttransS2TLabel_{nullptr},
        chttransT2SLabel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button add_{nullptr},
        remove_{nullptr}, up_{nullptr}, down_{nullptr}, reset_{nullptr},
        cancel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TabViewItem dictionaryTab_{nullptr},
        generalTab_{nullptr}, developerTab_{nullptr}, pluginTab_{nullptr},
        shortcutsTab_{nullptr}, skinTab_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel shortcutOptions_{nullptr};
    std::vector<winrt::Microsoft::UI::Xaml::FrameworkElement> editors_;
    ipc::InputMethodsReply catalog_;
    ipc::MethodConfigReply config_;
    std::vector<std::string> availableIds_;
    std::string pendingAddId_;
    winrt::Microsoft::UI::Xaml::Window addWindow_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ListView addLanguages_{nullptr},
        addCandidates_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button addConfirm_{nullptr};
    std::vector<std::string> addLanguageCodes_, addCandidateIds_;
    bool working_ = false, rendering_ = false, dialogOpen_ = false;
    enum class PageKind { InputMethod, Global };
    PageKind page_ = PageKind::InputMethod;
    win32::i18n::Translator translator_;
    bool languageInitialized_ = false;
    ipc::GlobalSettingsReply global_;
    ipc::MethodConfigReply chttransConfig_;
    bool chttransAvailable_ = false;
    std::array<winrt::Microsoft::UI::Xaml::Controls::TextBox, 7>
        shortcutEditors_{nullptr, nullptr, nullptr, nullptr,
                         nullptr, nullptr, nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton
        globalButton_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TabView globalPanel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ComboBox language_{nullptr},
        candidateLayout_{nullptr}, chttransEngine_{nullptr},
        chttransS2T_{nullptr}, chttransT2S_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel chttransSection_{nullptr};
    std::vector<std::string> chttransEngineValues_, chttransS2TValues_,
        chttransT2SValues_;
    winrt::Microsoft::UI::Xaml::Controls::ToggleSwitch detailedLogging_{
        nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock logStatus_{nullptr},
        logDirectory_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button logFolder_{nullptr};
    bool logRefresh_ = false;
    winrt::Microsoft::UI::Xaml::Controls::TextBlock status_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button confirm_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button retry_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TabView tabs_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ListView dictionaries_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock dictionaryDirectory_{
        nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock dictionaryStatus_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button dictionaryFolder_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ListView plugins_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock pluginDirectory_{nullptr},
        pluginStatus_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button pluginFolder_{nullptr};
    ipc::PluginsReply pluginReply_;
    bool pluginRefresh_ = false;
    winrt::Microsoft::UI::Xaml::Controls::ToggleSwitch webViewRenderMode_{
        nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Grid skinWebViewPanel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button skinFolder_{nullptr},
        refreshSkins_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ListView skins_{nullptr};
    ipc::SkinsReply skinReply_;
    std::vector<std::string> skinIds_;
    std::string selectedSkinDraft_{ipc::kDefaultSkinId};
    bool skinRefresh_ = false;
    bool skinConnected_ = false;
    winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer timer_{nullptr};
    ipc::DictionariesReply dictionaryReply_;
    bool dictionaryRefresh_ = false;
    unsigned dictionaryTicks_ = 0;
    bool loaded_ = false;
    bool visualsReleased_ = false;
    std::atomic<bool> closed_{false};
    std::function<void()> onClosed_;
    HANDLE activation_ = nullptr;
    HWND handle_ = nullptr;
    std::wstring activationProperty_;
};
} // namespace fcitx
