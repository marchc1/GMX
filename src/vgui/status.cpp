// A row in GameUI's loading dialog saying what the server is: while joining, and when the dialog says why the game was
// disconnected

#include "vgui/status.h"

#include "mathlib/mathlib.h"
#include "tier0/platform.h"
#include "tier1/strtools.h"
#include "vgui/IPanel.h"
#include "vgui/IScheme.h"
#include "vgui/ISurface.h"
#include "vgui/IVGui.h"
#include "vgui_controls/Controls.h"
#include "vgui_controls/Label.h"
#include "vgui_controls/PHandle.h"
#include "vgui_controls/Panel.h"

// last include
#include "tier0/memdbgon.h"

using namespace vgui;

namespace
{
	// dialog units, as GameUI's resource/LoadingDialogGMod.res
	const int sidePad = 12;
	const int bottomPad = 10;
	const int rowGap = 4;
	const int rowTall = 20;
	// the error layout's, as GameUI has it: between the message and the buttons, and under the buttons
	const int errorGap = 6;
	const int errorBottom = 20;

	const Color good(110, 190, 90, 255);
	const Color neutral(225, 160, 75, 255);
	const Color bad(225, 95, 75, 255);

	// A Marlett glyph, or a spinner. The scheme would reset the glyph's colour otherwise
	class IconLabel : public Label
	{
		DECLARE_CLASS_SIMPLE(IconLabel, Label);

	public:
		IconLabel(Panel* parent) : BaseClass(parent, "Icon", "")
		{
			SetContentAlignment(a_center);
		}

		void SetGlyph(char glyph, Color color)
		{
			char text[2] = {glyph, 0};
			SetText(text);
			m_color = color;
			m_spinner = false;
			SetFgColor(color);
		}

		// in the colour of the label beside it
		void SetSpinner(Label* colourFrom)
		{
			SetText("");
			m_colourFrom = colourFrom;
			m_spinner = true;
		}

	protected:
		void ApplySchemeSettings(IScheme* scheme) override
		{
			SetFont(scheme->GetFont("Marlett", IsProportional()));
			BaseClass::ApplySchemeSettings(scheme);
			SetFgColor(m_color);
		}

		void Paint() override
		{
			if (!m_spinner)
			{
				BaseClass::Paint();
				return;
			}

			// 12 round-ended spokes, the bright one steps round once a second with the rest fading behind it. A
			// pixel at a time with coverage for smooth edges: DrawLine doesn't draw right here
			const int spokes = 12;
			int wide, tall;
			GetSize(wide, tall);
			float cx = wide * 0.5f, cy = tall * 0.5f;
			float outer = MIN(wide, tall) * 0.42f, inner = outer * 0.5f, half = MAX(outer * 0.11f, 0.8f);
			int head = (int)(Plat_FloatTime() * spokes) % spokes;
			Color colour = m_colourFrom ? m_colourFrom->GetFgColor() : m_color;

			float dirX[spokes], dirY[spokes], fade[spokes];
			for (int i = 0; i < spokes; ++i)
			{
				float angle = i * (2.0f * M_PI_F / spokes);
				dirX[i] = sinf(angle);
				dirY[i] = -cosf(angle);
				fade[i] = 1.0f - ((head - i + spokes) % spokes) / (float)spokes * 0.85f;
			}

			int x0 = MAX(0, (int)(cx - outer - half - 1)), x1 = MIN(wide, (int)(cx + outer + half + 2));
			int y0 = MAX(0, (int)(cy - outer - half - 1)), y1 = MIN(tall, (int)(cy + outer + half + 2));
			for (int y = y0; y < y1; ++y)
			{
				for (int x = x0; x < x1; ++x)
				{
					float px = x + 0.5f - cx, py = y + 0.5f - cy;
					float alpha = 0;
					for (int i = 0; i < spokes; ++i)
					{
						// how far from the spoke's segment
						float t = clamp(px * dirX[i] + py * dirY[i], inner, outer);
						float ex = px - dirX[i] * t, ey = py - dirY[i] * t;
						float coverage = clamp(half + 0.5f - sqrtf(ex * ex + ey * ey), 0.0f, 1.0f);
						alpha = MAX(alpha, coverage * fade[i]);
					}
					if (alpha <= 0.01f)
						continue;
					surface()->DrawSetColor(colour.r(), colour.g(), colour.b(), (int)(colour.a() * alpha));
					surface()->DrawFilledRect(x, y, x + 1, y + 1);
				}
			}
		}

	private:
		Color m_color = good;
		Label* m_colourFrom = nullptr;
		bool m_spinner = false;
	};

	class StatusRow : public Panel
	{
		DECLARE_CLASS_SIMPLE(StatusRow, Panel);

	public:
		StatusRow(VPANEL dialog) : BaseClass(nullptr, "GmxServerStatus")
		{
			SetParent(dialog);
			SetPaintBackgroundEnabled(false);
			SetMouseInputEnabled(false);
			m_icon = new IconLabel(this);
			m_text = new Label(this, "Text", "");
			m_text->SetContentAlignment(Label::a_west);
		}

		void Show(int server)
		{
			if (server == m_shown)
				return;
			m_shown = server;
			switch (server)
			{
			case gmxVguiLocal:
				m_icon->SetGlyph('b', good);
				m_text->SetText("Local game");
				break;
			case gmxVguiGmx:
				m_icon->SetGlyph('b', good);
				m_text->SetText("The server runs GMX");
				break;
			case gmxVguiStock:
				m_icon->SetGlyph('r', neutral);
				m_text->SetText("Stock server: GMX stays off");
				break;
			case gmxVguiNewer:
				m_icon->SetGlyph('r', bad);
				m_text->SetText("The server runs a newer GMX: update to join");
				break;
			case gmxVguiOlder:
				m_icon->SetGlyph('r', bad);
				m_text->SetText("The server runs an older GMX");
				break;
			default:
				m_icon->SetSpinner(m_text);
				m_text->SetText("Checking the server for GMX...");
				break;
			}
		}

	protected:
		void PerformLayout() override
		{
			BaseClass::PerformLayout();
			int wide, tall;
			GetSize(wide, tall);
			m_icon->SetBounds(0, 0, tall, tall);
			m_text->SetBounds(tall + rowGap, 0, wide - tall - rowGap, tall);
		}

	private:
		IconLabel* m_icon;
		Label* m_text;
		int m_shown = -1;
	};

	VPANEL FindNamed(VPANEL panel, const char* wanted, int depth)
	{
		if (!panel || depth > 8)
			return 0;
		const char* name = ipanel()->GetName(panel);
		if (name && !V_strcmp(name, wanted))
			return panel;
		for (int i = 0, n = ipanel()->GetChildCount(panel); i < n; ++i)
		{
			if (VPANEL found = FindNamed(ipanel()->GetChild(panel, i), wanted, depth + 1))
				return found;
		}
		return 0;
	}

	VPANEL Child(VPANEL panel, const char* name)
	{
		for (int i = 0, n = ipanel()->GetChildCount(panel); i < n; ++i)
		{
			VPANEL child = ipanel()->GetChild(panel, i);
			if (!V_strcmp(ipanel()->GetName(child), name))
				return child;
		}
		return 0;
	}

	// Keeps the row in GameUI's loading dialog, which also says why the game was disconnected
	class Watcher : public Panel
	{
		DECLARE_CLASS_SIMPLE(Watcher, Panel);

	public:
		Watcher() : BaseClass(nullptr, "GmxStatusWatcher")
		{
			SetParent(surface()->GetEmbeddedPanel());
			SetBounds(0, 0, 0, 0);
			SetPaintEnabled(false);
			SetPaintBackgroundEnabled(false);
			SetMouseInputEnabled(false);
			SetKeyBoardInputEnabled(false);
			ivgui()->AddTickSignal(GetVPanel(), 0);
		}

	protected:
		void OnTick() override
		{
			VPANEL dialog = m_dialog ? ivgui()->HandleToPanel(m_dialog) : 0;
			if (!dialog)
			{
				m_dialog = 0;
				if (--m_wait > 0)
					return;
				m_wait = 10;
				dialog = FindNamed(surface()->GetEmbeddedPanel(), "LoadingDialog", 0);
				if (!dialog)
					return;
				m_dialog = ivgui()->PanelToHandle(dialog);
			}
			if (!ipanel()->IsVisible(dialog))
			{
				m_tall = 0;
				return;
			}
			StatusRow* row = static_cast<StatusRow*>(m_row.Get());
			if (!row || row->GetVParent() != dialog)
			{
				row = new StatusRow(dialog);
				m_row = row;
				m_tall = 0;
			}
			int server = host->server();
			VPANEL copy = Child(dialog, "CopyButton");
			if (copy && ipanel()->IsVisible(copy))
			{
				// the error layout: only about a server that answered
				bool answered = server != gmxVguiLocal && server != gmxVguiChecking;
				row->SetVisible(answered);
				if (answered)
					FitError(dialog, row);
			}
			else
			{
				row->SetVisible(true);
				FitLoading(dialog, row);
			}
			row->Show(server);
		}

	private:
		int Scale(VPANEL dialog, int value)
		{
			if (!ipanel()->IsProportional(dialog))
				return value;
			return scheme()->GetProportionalScaledValueEx(ipanel()->GetScheme(dialog), value);
		}

		// Loading: one more line at the bottom, the dialog growing upwards as it sits on the bottom of the screen
		void FitLoading(VPANEL dialog, StatusRow* row)
		{
			int x, y, wide, tall;
			ipanel()->GetPos(dialog, x, y);
			ipanel()->GetSize(dialog, wide, tall);
			if (tall == m_tall)
				return;
			// GameUI laid it out again
			int base = tall;
			m_tall = base + Scale(dialog, rowGap + rowTall);
			ipanel()->SetSize(dialog, wide, m_tall);
			ipanel()->SetPos(dialog, x, y + base - m_tall);
			row->SetBounds(Scale(dialog, sidePad), base - Scale(dialog, bottomPad) + Scale(dialog, rowGap), wide - 2 * Scale(dialog, sidePad),
				Scale(dialog, rowTall));
		}

		// The error: GameUI fits the message, then the buttons under it, once. The row goes between them and the
		// buttons move down, the dialog staying about its middle. Sizing it again makes GameUI put the buttons back
		// where its .res has them, so this is checked every tick
		void FitError(VPANEL dialog, StatusRow* row)
		{
			VPANEL info = Child(dialog, "InfoLabel");
			if (!info)
				return;
			int ix, iy, iw, ih;
			ipanel()->GetPos(info, ix, iy);
			ipanel()->GetSize(info, iw, ih);
			int gap = Scale(dialog, errorGap);
			int rowY = iy + ih + gap;
			int buttonsY = rowY + Scale(dialog, rowTall) + gap;
			int wantTall = 0;
			for (const char* name : {"CopyButton", "CancelButton"})
			{
				VPANEL button = Child(dialog, name);
				if (!button)
					continue;
				int bx, by, bw, bh;
				ipanel()->GetPos(button, bx, by);
				ipanel()->GetSize(button, bw, bh);
				if (by != buttonsY)
					ipanel()->SetPos(button, bx, buttonsY);
				wantTall = MAX(wantTall, buttonsY + bh + Scale(dialog, errorBottom));
			}
			int rx, ry, rw, rh;
			row->GetBounds(rx, ry, rw, rh);
			if (rx != ix || ry != rowY || rw != iw)
				row->SetBounds(ix, rowY, iw, Scale(dialog, rowTall));
			int x, y, wide, tall;
			ipanel()->GetPos(dialog, x, y);
			ipanel()->GetSize(dialog, wide, tall);
			if (wantTall && tall != wantTall)
			{
				ipanel()->SetSize(dialog, wide, wantTall);
				ipanel()->SetPos(dialog, x, y - (wantTall - tall) / 2);
			}
		}

		HPanel m_dialog = 0;
		PHandle m_row;
		int m_wait = 0;
		int m_tall = 0;
	};
}

bool InstallStatus()
{
	new Watcher();
	Say("the loading dialog says what the server is");
	return true;
}
