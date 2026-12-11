#include "updater/window.h"

#include "updater/system.h"

#include <Mw/Milsko.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace gmx::updater
{
	namespace
	{
		/// Garry's Mod's Derma: its default skin's frame, labels, buttons, text boxes and progress bar
		namespace derma
		{
			constexpr const char* Frame = "#6c6f72";
			constexpr const char* Text = "#d1d1d1";
			constexpr const char* BrightText = "#ffffff";
			constexpr const char* Button = "#e6e6e6";
			constexpr const char* ButtonText = "#525252";
			constexpr const char* Field = "#ffffff";
			constexpr const char* FieldText = "#141414";
			constexpr const char* Track = "#f0f0f0";
			constexpr const char* Fill = "#39f258";
		}

		void Colour(MwWidget widget, const char* background, const char* foreground)
		{
			MwSetString(widget, MwNbackground, background);
			MwSetString(widget, MwNforeground, foreground);
		}

		/// Derma's look for a widget of that class
		void Style(MwWidget widget, MwClass type)
		{
			if (type == MwButtonClass)
				Colour(widget, derma::Button, derma::ButtonText);
			else if (type == MwEntryClass || type == MwComboBoxClass)
				Colour(widget, derma::Field, derma::FieldText);
			else if (type == MwProgressBarClass)
				Colour(widget, derma::Track, derma::Fill);
			else
				Colour(widget, derma::Frame, derma::Text);
		}

		/// Derma's font, Tahoma at 13 pixels, where the system has it. Kept for as long as the window
		void* LoadFont(const char* file)
		{
#if defined(_WIN32)
			static std::vector<std::vector<unsigned char>> loaded;
			auto windows = Environment("WINDIR");
			if (!windows)
				return nullptr;
			std::ifstream stream(PathFromText(*windows) / "Fonts" / file, std::ios::binary);
			if (!stream)
				return nullptr;
			auto& data = loaded.emplace_back((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
			return MwFontLoad(data.data(), static_cast<unsigned>(data.size()));
#else
			(void)file;
			return nullptr;
#endif
		}

		constexpr int Width = 520;
		constexpr int Height = 240;
		constexpr int Margin = 16;
		constexpr auto Frame = std::chrono::milliseconds(15);

		std::string KindLabel(update::Kind kind)
		{
			switch (kind)
			{
			case update::Kind::Win64Client:
				return "Garry's Mod (the game)";
			case update::Kind::Win64Dedicated:
			case update::Kind::Linux64Dedicated:
				return "Dedicated server";
			}
			return "";
		}

		struct Ui
		{
			MwWidget window = nullptr;
			std::vector<update::Kind> kinds = LocalKinds();

			// the installer's
			std::vector<MwWidget> asking;
			MwWidget folder = nullptr;
			MwWidget kind = nullptr;
			MwWidget message = nullptr;

			// the job's
			MwWidget status = nullptr;
			MwWidget bar = nullptr;
			MwWidget close = nullptr;

			Status progress;
			std::thread worker;
			bool running = false;
			bool done = false;
			bool quit = false;
			bool autoClose = false;
			std::optional<std::filesystem::path> zip;
			std::chrono::steady_clock::time_point doneAt;

			MwWidget Add(MwClass type, int x, int y, int w, int h, const char* text = nullptr)
			{
				auto* widget = text ? MwVaCreateWidget(type, "widget", window, x, y, static_cast<unsigned>(w), static_cast<unsigned>(h), MwNtext, text, nullptr)
									: MwVaCreateWidget(type, "widget", window, x, y, static_cast<unsigned>(w), static_cast<unsigned>(h), nullptr);
				Style(widget, type);
				// lined up with the fields
				if (type == MwLabelClass)
					MwSetInteger(widget, MwNalignment, MwALIGNMENT_BEGINNING);
				return widget;
			}

			void ChooseKindFor(const std::filesystem::path& root)
			{
				auto found = KindOf(root);
				for (std::size_t i = 0; found && i < kinds.size(); ++i)
				{
					if (kinds[i] == *found)
						MwSetInteger(kind, MwNvalue, static_cast<int>(i));
				}
			}

			void Ask()
			{
				auto folders = SteamGameFolders();
				std::filesystem::path suggested;
				for (const auto& found : folders)
				{
					auto foundKind = KindOf(found);
					if (foundKind && std::find(kinds.begin(), kinds.end(), *foundKind) != kinds.end())
					{
						suggested = found;
						break;
					}
				}
				auto* heading = Add(MwLabelClass, Margin, Margin, Width - 2 * Margin, 20, "Install GMX into Garry's Mod");
				MwSetString(heading, MwNforeground, derma::BrightText);
				MwSetInteger(heading, MwNbold, 1);
				asking.push_back(heading);
				asking.push_back(Add(MwLabelClass, Margin, 48, Width - 2 * Margin, 18, "Folder"));
				folder = Add(MwEntryClass, Margin, 70, Width - 2 * Margin - 30, 26, TextFromPath(suggested).c_str());
				asking.push_back(folder);
				auto* browse = Add(MwButtonClass, Width - Margin - 26, 70, 26, 26, "...");
				asking.push_back(browse);
				asking.push_back(Add(MwLabelClass, Margin, 106, Width - 2 * Margin, 18, "Install for"));
				kind = Add(MwComboBoxClass, Margin, 128, 240, 26);
				asking.push_back(kind);
				for (std::size_t i = 0; i < kinds.size(); ++i)
					MwComboBoxAdd(kind, static_cast<int>(i), KindLabel(kinds[i]).c_str());
				MwSetInteger(kind, MwNvalue, 0);
				if (!suggested.empty())
					ChooseKindFor(suggested);
				message = Add(MwLabelClass, Margin, 164, Width - 2 * Margin, 20,
					suggested.empty() ? "Choose your Garry's Mod folder" : "Found through Steam");
				asking.push_back(message);
				auto* install = Add(MwButtonClass, Width - Margin - 200, Height - Margin - 28, 96, 28, "Install");
				asking.push_back(install);
				auto* cancel = Add(MwButtonClass, Width - Margin - 96, Height - Margin - 28, 96, 28, "Cancel");
				asking.push_back(cancel);

				MwAddUserHandler(browse, MwNactivateHandler, &OnBrowse, this);
				MwAddUserHandler(install, MwNactivateHandler, &OnInstall, this);
				MwAddUserHandler(cancel, MwNactivateHandler, &OnCancel, this);
			}

			void Start(Job job)
			{
				if (!job.zip)
					job.zip = zip;
				for (auto* widget : asking)
					MwDestroyWidget(widget);
				asking.clear();
				status = Add(MwLabelClass, Margin, 40, Width - 2 * Margin, 40, "Starting");
				bar = Add(MwProgressBarClass, Margin, 96, Width - 2 * Margin, 20);
				close = Add(MwButtonClass, Width - Margin - 96, Height - Margin - 28, 96, 28, "Close");
				MwSetInteger(close, MwNdisabled, 1);
				MwAddUserHandler(close, MwNactivateHandler, &OnCancel, this);
				running = true;
				worker = std::thread([this, job] { Run(job, progress); });
			}

			void Refresh()
			{
				if (!running)
					return;
				auto view = progress.Read();
				MwSetString(status, MwNtext, view.text.c_str());
				int value = view.progress >= 0.0 ? static_cast<int>(view.progress * 100.0) : 0;
				if (view.progress < 0.0 && !view.finished)
				{
					// still busy, for how long isn't known
					auto now = std::chrono::steady_clock::now().time_since_epoch();
					value = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count() / 20 % 100);
				}
				MwSetInteger(bar, MwNvalue, value);
				if (view.finished && !done)
				{
					done = true;
					doneAt = std::chrono::steady_clock::now();
					worker.join();
					MwSetInteger(close, MwNdisabled, 0);
					// a button only draws itself again for its text
					MwForceRender(close);
				}
				// long enough to read
				if (done && autoClose && progress.Read().succeeded && std::chrono::steady_clock::now() - doneAt > std::chrono::seconds(2))
					quit = true;
			}

			static void MWAPI OnBrowse(MwWidget, void* user, void*)
			{
				auto* ui = static_cast<Ui*>(user);
				auto* chooser = MwDirectoryChooser(ui->window, "Garry's Mod folder");
				MwAddUserHandler(chooser, MwNdirectoryChosenHandler, &OnChosen, ui);
			}

			static void MWAPI OnChosen(MwWidget, void* user, void* call)
			{
				auto* ui = static_cast<Ui*>(user);
				const auto* path = static_cast<const char*>(call);
				if (!path)
					return;
				MwSetString(ui->folder, MwNtext, path);
				ui->ChooseKindFor(PathFromText(path));
			}

			static void MWAPI OnInstall(MwWidget, void* user, void*)
			{
				auto* ui = static_cast<Ui*>(user);
				const char* text = MwGetString(ui->folder, MwNtext);
				auto root = PathFromText(text ? text : "");
				auto chosen = MwGetInteger(ui->kind, MwNvalue);
				if (chosen < 0 || chosen >= static_cast<int>(ui->kinds.size()))
					chosen = 0;
				auto kind = ui->kinds[static_cast<std::size_t>(chosen)];
				auto found = KindOf(root);
				if (!found)
				{
					MwSetString(ui->message, MwNtext, "That folder isn't a Garry's Mod install (it has no garrysmod folder)");
					return;
				}
				if (*found != kind)
				{
					MwSetString(ui->message, MwNtext, std::format("That folder is a {} install", KindLabel(*found)).c_str());
					return;
				}
				ui->Start({.root = root, .kind = kind});
			}

			static void MWAPI OnCancel(MwWidget, void* user, void*)
			{
				auto* ui = static_cast<Ui*>(user);
				if (!ui->running || ui->done)
					ui->quit = true;
			}

			static void MWAPI OnClose(MwWidget, void* user, void*)
			{
				// it can't stop halfway: the window stays until the job is done
				OnCancel(nullptr, user, nullptr);
			}
		};
	}

	bool RunWindow(std::optional<Job> job, bool closeWhenDone, std::optional<std::filesystem::path> zip)
	{
		MwLibraryInit();
		Ui ui;
		ui.autoClose = closeWhenDone;
		ui.zip = zip;
		ui.window = MwVaCreateWidget(MwWindowClass, "gmx", nullptr, MwDEFAULT, MwDEFAULT, Width, Height, MwNtitle,
			job ? "GMX updater" : "GMX installer", nullptr);
		if (!ui.window)
			return false;
		Colour(ui.window, derma::Frame, derma::Text);
		// text boxes take the monospace one
		if (auto* font = LoadFont("tahoma.ttf"))
		{
			MwSetPointer(ui.window, MwNfont, font);
			MwSetPointer(ui.window, MwNmonospaceFont, font);
		}
		if (auto* bold = LoadFont("tahomabd.ttf"))
			MwSetPointer(ui.window, MwNboldFont, bold);
		MwAddUserHandler(ui.window, MwNcloseHandler, &Ui::OnClose, &ui);
		if (job)
			ui.Start(*job);
		else
			ui.Ask();
		while (!ui.quit)
		{
			bool broke = false;
			while (MwPending(ui.window))
			{
				if (MwStep(ui.window) != 0)
				{
					broke = true;
					break;
				}
			}
			ui.Refresh();
			if (broke && (!ui.running || ui.done))
				break;
			std::this_thread::sleep_for(Frame);
		}
		if (ui.worker.joinable())
			ui.worker.join();
		bool succeeded = ui.done && ui.progress.Read().succeeded;
		MwDestroyWidget(ui.window);
		return succeeded;
	}
}
