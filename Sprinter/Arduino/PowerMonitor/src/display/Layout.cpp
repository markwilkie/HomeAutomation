#include "Layout.h"
#include "PowerLogger.h"

LGFX lcd;

//Every ten minutes for 9 hours
SparkLine<float> nightSparkAh(NIGHT_AH_DUR/NIGHT_AH_INT, [&](const int x0, const int y0, const int x1, const int y1) { 
    lcd.drawLine(x0, y0, x1, y1,WATER_RANGE);
});
//Every 20 minutes for 24 hours  (if there's too many elements, it'll miss peaks because of scaling)
SparkLine<float> daySparkAh(DAY_AH_DUR/DAY_AH_INT, [&](const int x0, const int y0, const int x1, const int y1) { 
    lcd.drawLine(x0, y0, x1, y1,BATTERY_FILL);
});  

void Layout::init()
{
    //Setup screen
    screen.init();
}

/*
 * drawInitialScreen() - Render the main dashboard layout
 * 
 * Creates the complete UI structure for the power monitoring screen.
 * Called once at startup and after returning from detail screens.
 * 
 * SCREEN LAYOUT (480x320 pixels, landscape):
 * 
 * TOP BAR:
 * - Title "Sprinkle Data" centered
 * - DateTime display (left)
 * - WiFi indicator (right)
 * - BLE indicator (right of WiFi)
 * 
 * LEFT SIDE (x 0-94, y 45-319), see drawBatteryArea():
 * - One battery (the pair): 63x160 bar, percent, volts, Ah ("est"), hours, days since full
 * - Or, after a press, Bat1 and Bat2 (30x160 each) with volts, amps, temp, C/D dots
 * 
 * CENTER:
 * - Circular charge meter (outer ring, green-to-red)
 * - Circular draw meter (inner ring, red-to-green)
 * - Voltage display below center
 * - Sparklines: Night (moon icon), Day (calendar icon)
 * 
 * RIGHT SIDE:
 * - Gas bar meter (30x160)
 * - Water bar meter (30x160, adjacent)
 * - Percentage displays above
 * - Days remaining below
 * 
 * BOTTOM:
 * - Battery icon with C-MOS/D-MOS indicators
 * - Battery amps and temperature
 * - Van/Sun icons for alternator/solar
 * - Heater indicator bitmap (shown when active)
 */
void Layout::drawInitialScreen()
{
    // Clear the screen first
    lcd.fillScreen(TFT_BLACK);
    
    // Reset text size to default
    lcd.setTextSize(1);
    
    //Static labels
    lcd.setTextColor(TFT_WHITE);
    lcd.drawString("Sprinkle Data",(lcd.width()/2)-(lcd.textWidth("Sprinkle Data")), 5, 4);	

    //Init circular meters
	int cntrOffsetY=20;
    int cx=(lcd.width()/2);
    int cy=(lcd.height()/2)+cntrOffsetY;
    centerOutMeter.initMeter(&lcd,0,20,cx,cy,90,RED2GREEN); 
    centerInMeter.initMeter(&lcd,0,20,cx,cy,70,GREEN2RED); 

	//Draw online indicator and datetime
	setWifiIndicator(false);
	setBLEIndicator(0x808080);
	dateTime.drawText(3,3,"n/a",2,TFT_WHITE);

    //Bitmap based meters
    //(char* label,int vmin, int vmax, int scale, BitmapConfig *bitmapConfig);
    int lx=5; int ly=80;

	// Battery bars: positions only; drawBatteryArea() draws the view that is showing
	battery1Config.x = lx;
	battery1Config.y = ly;
	battery1Config.width = 30;
	battery1Config.height = 160;
	battery1Config.color = TFT_ORANGE;  // Outline color
	battery2Config = battery1Config;
	battery2Config.x = lx + 30 + 3;     // 3 pixels right of battery 1
	drawBatteryArea();

	// Water bar meter (30x160 vertical bar)
	int waterX = lcd.width() - 30 - lx;
	int waterY = ly;
	waterConfig.x = waterX;
	waterConfig.y = waterY;
	waterConfig.width = 30;
	waterConfig.height = 160;
	waterConfig.color = TFT_YELLOW;  // Outline color
	waterMeter.drawMeter(&lcd, waterX, waterY, 30, 160, TFT_WHITE, 3);
	waterTitle.drawText(waterX + 15 - (lcd.textWidth("Water") / 2), waterY - 30, "Water", 1, TFT_WHITE);
	waterPercent.drawCenterText(waterX + 15, waterY - 15, 0, 0, "%", 1, TFT_WHITE);

	// Gas bar meter (30x160 vertical bar, 5 pixels left of water meter)
	int gasX = waterX - 30 - 5;
	int gasY = ly;
	gasConfig.x = gasX;
	gasConfig.y = gasY;
	gasConfig.width = 30;
	gasConfig.height = 160;
	gasConfig.color = TFT_YELLOW;  // Outline color
	gasMeter.drawMeter(&lcd, gasX, gasY, 30, 160, TFT_WHITE, 3);
	gasTitle.drawText(gasX + 15 - (lcd.textWidth("Gas") / 2), gasY - 30, "Gas", 1, TFT_WHITE);
	gasPercent.drawCenterText(gasX + 15, gasY - 15, 0, 0, "%", 1, TFT_WHITE);

	//show moon
	moonConfig.x=battery2Config.x+battery2Config.width+20+8;
	moonConfig.y=battery2Config.y+10;
	moonConfig.bmArray=moonBitmap;
	moonConfig.width=30;
	moonConfig.height=26;
	moonConfig.color=WATER_RANGE;
	lcd.drawBitmap(moonConfig.x, moonConfig.y, moonConfig.bmArray,  moonConfig.width,  moonConfig.height,  moonConfig.color);

	//show calendar (position relative to gas meter, which is leftmost)
	calendarConfig.x=gasConfig.x-50-8;
	calendarConfig.y=gasConfig.y+10;
	calendarConfig.bmArray=calendarBitmap;
	calendarConfig.width=32;
	calendarConfig.height=32;
	calendarConfig.color=BATTERY_FILL;
	lcd.drawBitmap(calendarConfig.x, calendarConfig.y, calendarConfig.bmArray,  calendarConfig.width,  calendarConfig.height,  calendarConfig.color);	

	//Text for night/day
	nightAh.drawRightText(moonConfig.x+10,moonConfig.y-25,0,0,"Ah",2,WATER_RANGE);
	dayAh.drawRightText(calendarConfig.x-25,calendarConfig.y-25,0,0,"Ah",2,BATTERY_FILL);

	//Battery icons w/ annotations
	int batVanOffset=30;   //higher number moves each icon towards the middle
	int totalBatteryWidth = 63;  // Two 30px meters + 3px gap
	lcd.drawBitmap(lx+totalBatteryWidth+batVanOffset, lcd.height()-67, batteryIconBitmap,  50,  32,  TFT_LIGHTGRAY);
	cmosIndicator.drawCircle(lx+totalBatteryWidth+batVanOffset+15,lcd.height()-47,5,TFT_BLACK,TFT_LIGHTGREY);  //c-mos indicator
	dmosIndicator.drawCircle(lx+totalBatteryWidth+batVanOffset+35,lcd.height()-47,5,TFT_BLACK,TFT_LIGHTGREY);  //d-mos indicator
	batteryAmps.drawCenterText(lx+totalBatteryWidth+batVanOffset+25, lcd.height()-80,0,0,"A",2,TFT_LIGHTGRAY);
	batteryTemp.drawCenterText(lx+totalBatteryWidth+batVanOffset+25,lcd.height()-25,0,0,"F",2,TFT_WHITE);

	//config battery heater bitmap
	heaterConfig.x=lx+totalBatteryWidth+batVanOffset;
	heaterConfig.y=lcd.height()-37;
	heaterConfig.bmArray=heaterBitmap;
	heaterConfig.width=50;
	heaterConfig.height=15;
	heaterConfig.color=TFT_RED;

	//Draw van
	lcd.drawBitmap(lcd.width()-(lx+totalBatteryWidth+batVanOffset+25), lcd.height()-85, sunBitmap,  40,  40,  BATTERY_FILL);
	solarAmps.drawCenterText(lcd.width()-(lx+totalBatteryWidth+batVanOffset+35), lcd.height()-83,15,0,"A",2,BATTERY_FILL);
	lcd.drawBitmap(lcd.width()-(lx+totalBatteryWidth+batVanOffset+50), lcd.height()-70, vanBitmap,  40,  40,  TFT_LIGHTGREY);
	alternaterAmps.drawCenterText(lcd.width()-(lx+totalBatteryWidth+batVanOffset), lcd.height()-45,0,0,"A",2,TFT_LIGHTGREY);
	chargerTemp.drawCenterText(lcd.width()-(lx+totalBatteryWidth+batVanOffset+20),lcd.height()-25,0,0,"F",2,TFT_WHITE);
}

/*
 * drawBatteryArea() - Clear the battery area (x 0-94, y 45-319) and draw the
 * titles and bar outlines of the view that is showing. The values follow in
 * updateLCD() and updateBitmaps().
 *
 * One 63 px bar, "Battery", percent above, time left (or to full) below.
 * Per-battery values moved to the battery screen (showBatteryDetail), 2027-01-01.
 */
void Layout::drawBatteryArea()
{
	lcd.fillRect(0, BATTERY_AREA_TOP, BATTERY_AREA_RIGHT + 1, lcd.height() - BATTERY_AREA_TOP, TFT_BLACK);
	lcd.setTextSize(1);

	int x = battery1Config.x;
	int y = battery1Config.y;
	int pairWidth = battery2Config.x + battery2Config.width - x;  // 63
	int pairX = x + pairWidth / 2;

	if(displayData.batteryView == VIEW_PAIR)
	{
		pairMeter.drawMeter(&lcd, x, y, pairWidth, battery1Config.height, TFT_WHITE, 3);
		pairTitle.drawCenterString(pairX, y - 30, "Battery", 1, TFT_WHITE);
		pairPercentText.drawCenterText(pairX, y - 15, 0, 0, "%", 1, TFT_WHITE);
	}
}

// Bat1/Bat2 column: one line of font 1, centered
static void formatAmps(char* buf, size_t len, float amps)
{
	// 5 characters fit in the 30 px column: drop the decimal from 10 A up
	if(fabsf(amps) >= 10) snprintf(buf, len, "%.0fA", amps);
	else snprintf(buf, len, "%.1fA", amps);
}

// Battery icon dots: green = both on, orange = only one, grey = neither
static uint16_t mosCountColor(int count)
{
	if(count >= 2) return TFT_GREEN;
	if(count == 1) return TFT_ORANGE;
	return TFT_LIGHTGREY;
}

bool Layout::isBatteryRegion(int x, int y)
{
	if(x <= BATTERY_AREA_RIGHT && y >= BATTERY_AREA_TOP)
		return true;
	return isBatteryIconRegion(x, y);
}

void Layout::setWifiIndicator(bool online)
{
	if(online)
		lcd.drawBitmap(lcd.width()-25, 3, wifiBitmap,  22,  22,  TFT_WHITE);
	else
		lcd.drawBitmap(lcd.width()-25, 3, wifiBitmap,  22,  22,  TFT_BLACK);
}

/*
 * drawCheckMark() - A warning triangle with "!" left of the BT icon: yellow = a fault worth
 * a look, red = act now (PLAN.md "Health checks"), nothing when all are green. A tap on it
 * opens the fault screen.
 */
#define CHECK_MARK_X 90      // Left edge, from the right edge of the screen
void Layout::drawCheckMark()
{
	int x = lcd.width() - CHECK_MARK_X;
	lcd.fillRect(x, 2, 26, 24, TFT_BLACK);
	if(displayData.checkLevel == 0) return;
	uint16_t c = displayData.checkLevel == 2 ? TFT_RED : TFT_YELLOW;
	int cx = x + 13;
	lcd.fillTriangle(cx, 3, x + 1, 24, x + 25, 24, c);   // 24 wide, 21 tall
	lcd.fillRect(cx - 1, 10, 3, 8, TFT_BLACK);           // The "!"
	lcd.fillRect(cx - 1, 20, 3, 2, TFT_BLACK);
}

bool Layout::isCheckRegion(int x, int y)
{
	return displayData.checkLevel > 0 && x >= lcd.width() - CHECK_MARK_X - 15 && x <= lcd.width() - CHECK_MARK_X + 35 && y < 45;
}

// Word-wrap text at font 2 into lines no wider than w; returns the y after the last line
static int printWrapped(LGFX& lcd, const char* text, int x, int y, int w)
{
	char line[100];
	const char* p = text;
	while(*p)
	{
		int n = 0, lastSpace = -1;
		while(p[n] && n < (int)sizeof(line) - 1)
		{
			line[n] = p[n];
			line[n + 1] = 0;
			if(lcd.textWidth(line) > w) break;
			if(p[n] == ' ') lastSpace = n;
			n++;
		}
		if(p[n] && lastSpace > 0) n = lastSpace;   // Break at the last space that fits
		memcpy(line, p, n);
		line[n] = 0;
		lcd.setCursor(x, y);
		lcd.print(line);
		y += 18;
		p += n;
		while(*p == ' ') p++;
	}
	return y;
}

/*
 * showFaults() - Every active fault, red first: its name in its color, then the evidence.
 * A tap anywhere goes back (and it goes back by itself like the other detail screens).
 */
void Layout::showFaults(HealthChecks* checks)
{
	lcd.fillScreen(TFT_BLACK);
	lcd.setTextFont(1);
	lcd.setTextSize(2);
	lcd.setTextColor(TFT_YELLOW, TFT_BLACK);
	lcd.setCursor(10, 5);
	lcd.print("Faults");

	int y = 34, n = 0;
	CheckLevel level;
	const char *fault, *evidence;
	while(checks && checks->getActive(n, level, fault, evidence))
	{
		if(y > lcd.height() - 60)
		{
			int more = 0;
			while(checks->getActive(n + more, level, fault, evidence)) more++;
			lcd.setTextFont(2);
			lcd.setTextSize(1);
			lcd.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
			lcd.setCursor(10, y);
			lcd.printf("+%d more (phone alert / Sunday email)", more);
			break;
		}
		lcd.setTextFont(1);
		lcd.setTextSize(2);
		lcd.setTextColor(level == CHECK_RED ? TFT_RED : TFT_YELLOW, TFT_BLACK);
		lcd.setCursor(10, y);
		lcd.print(fault);
		y += 20;
		lcd.setTextFont(2);
		lcd.setTextSize(1);
		lcd.setTextColor(TFT_WHITE, TFT_BLACK);
		y = printWrapped(lcd, evidence, 20, y, lcd.width() - 30) + 8;
		n++;
	}
	if(n == 0)
	{
		lcd.setTextColor(TFT_GREEN, TFT_BLACK);
		lcd.setCursor(10, 40);
		lcd.print("No faults");
	}
	lcd.setTextFont(1);
	lcd.setTextSize(1);
	lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
	lcd.setCursor(lcd.width() - 100, lcd.height() - 10);
	lcd.print("tap to go back");
}

/*
 * setBLEIndicator() - BLEManager sends 24-bit RGB (0x0000FF blue, 0xFFFF00 yellow,
 * 0x808080 grey, 0 black). LovyanGFX reads a plain int as RGB565 (colortype.hpp,
 * get_fp_convert_src), so map to the library's own 565 colors; anything else is
 * passed as RGB888. The first change is logged to check the screen against it.
 */
void Layout::setBLEIndicator(uint32_t color)
{
	uint16_t c565;
	switch(color) {
		case 0x0000FF: c565 = TFT_BLUE; break;
		case 0xFFFF00: c565 = TFT_YELLOW; break;
		case 0x808080: c565 = TFT_DARKGREY; break;
		case 0x000000: c565 = TFT_BLACK; break;
		default: c565 = lcd.color565((color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF); break;
	}
	static uint32_t lastColor = 0xFFFFFFFF;
	if(color != lastColor) {
		logger.log(INFO, "BLE indicator: %lu", (unsigned long)color);
		lastColor = color;
	}
	lcd.drawBitmap(lcd.width()-60, 3, bleBitmap, 23, 23, c565);
}

bool Layout::isBLERegion(int x,int y)
{
	if(x>lcd.width()-100 && y<100)
		return true;

	return false;
}

bool Layout::isWaterRegion(int x,int y)
{
	// Check if touch is within water meter bounds
	// waterConfig has x, y, width, height
	if(x >= waterConfig.x && x <= waterConfig.x + waterConfig.width &&
	   y >= waterConfig.y && y <= waterConfig.y + waterConfig.height)
		return true;

	return false;
}

bool Layout::isBatteryIconRegion(int x,int y)
{
	// Battery icon is at lx+totalBatteryWidth+batVanOffset, lcd.height()-67
	// Icon is 50x32 pixels
	int lx=5;
	int batVanOffset=30;
	int totalBatteryWidth = 63;
	int iconX = lx+totalBatteryWidth+batVanOffset;
	int iconY = lcd.height()-67;
	
	if(x >= iconX && x <= iconX + 50 &&
	   y >= iconY && y <= iconY + 32)
		return true;

	return false;
}

bool Layout::isVanRegion(int x, int y)
{
	// Van icon is at lcd.width()-(lx+totalBatteryWidth+batVanOffset+50), lcd.height()-70
	// Using a larger touch area for the whole van/solar region
	int lx=5;
	int batVanOffset=30;
	int totalBatteryWidth = 63;
	int iconX = lcd.width()-(lx+totalBatteryWidth+batVanOffset+60);
	int iconY = lcd.height()-100;
	int regionWidth = 80;
	int regionHeight = 90;
	
	if(x >= iconX && x <= iconX + regionWidth &&
	   y >= iconY && y <= iconY + regionHeight)
		return true;

	return false;
}

bool Layout::isCenterRegion(int x, int y)
{
	// Center region is roughly middle third of screen
	int centerX = lcd.width() / 2;
	int centerY = lcd.height() / 2;
	int regionSize = 80;  // 80 pixel radius from center
	
	if(x >= centerX - regionSize && x <= centerX + regionSize &&
	   y >= centerY - regionSize && y <= centerY + regionSize)
		return true;
	
	return false;
}

void Layout::updateBitmaps()
{
	//update bar meters - use grey fill for stale or offline devices
    // Grey unless the pair's numbers are current
    uint16_t pairFill = (displayData.pairStatus != DEVICE_ONLINE || !displayData.pairKnown) ? TFT_DARKGREY : 0;
    pairMeter.updateLevel(&lcd, displayData.pairKnown ? displayData.pairPercent : 0, pairFill);
    waterMeter.updateLevel(&lcd, displayData.stateOfWater);
    gasMeter.updateLevel(&lcd, displayData.stateOfGas);
}

/*
 * updateLCD() - Refresh all dynamic display elements
 * 
 * Called every SCR_UPDATE_TIME (500ms) from ScreenController.
 * Updates text values, meters, and indicators with current data.
 * 
 * UPDATE SEQUENCE:
 * 1. DateTime string (from RTC)
 * 2. Center circular meters (charge/draw amps)
 * 3. Voltage display
 * 4. Battery area: the pair, or Bat1 and Bat2 (whichever view is showing)
 * 5. Water/gas percentage and days remaining
 * 6. Hertz counter (BLE data rate indicator)
 * 7. BT2 values (temps, solar/alternator amps)
 * 8. Sparklines (night/day power consumption)
 * 10. Heater bitmap (shown/hidden)
 * 11. CMOS/DMOS indicator circles
 * 
 * COLOR CODING BY DEVICE STATUS:
 * - DEVICE_ONLINE: TFT_WHITE text, normal fill
 * - DEVICE_STALE/OFFLINE: TFT_RED text, TFT_DARKGREY fill
 * 
 * Note: updateBitmaps() handles bar meter fills separately.
 */
void Layout::updateLCD(ESP32Time *rtc)
{
	//datetime
	dateTime.updateText((rtc->getTime("%m/%d %H:%M:%S")).c_str());

	drawCheckMark();

	//update center meter
    centerOutMeter.drawMeter(displayData.chargeAmps);
    centerInMeter.drawMeter(displayData.drawAmps);
    centerInMeter.drawText("A",displayData.netAmps);

    //update text values
	lcd.setTextFont(4);
	lcd.setTextSize(1);
    volts.drawText((lcd.width()/2)-(lcd.textWidth("99.9V")/2),centerInMeter.getY()+70,displayData.currentVolts,1,"V",4,TFT_WHITE);

	//(int x,int y,float value,int dec,const char *label,int font);
	//(BitmapConfig *bmCfg,int offset,float value,int dec,const char *label,int font)
	bool pairOnline = displayData.sok1Status == DEVICE_ONLINE && displayData.sok2Status == DEVICE_ONLINE;
	updatePairView(displayData.pairStatus == DEVICE_ONLINE);
    // Water days left - centered below water meter, number only
    waterDaysLeft.drawCenterText(waterConfig.x + 15, waterConfig.y + waterConfig.height + 5, displayData.waterDaysRem, 1, "D", 1, TFT_WHITE);
    // Gas days left - centered below gas meter, number only
    gasDaysLeft.drawCenterText(gasConfig.x + 15, gasConfig.y + gasConfig.height + 5, displayData.gasDaysRem, 1, "D", 1, TFT_WHITE);
    waterPercent.updateText(displayData.stateOfWater);
    gasPercent.updateText(displayData.stateOfGas);
    hertz.drawRightText(lcd.width()-10,lcd.height()-15,displayData.currentHertz,0,"Hz",2,TFT_WHITE);

	// Battery icon values come from the SOKs: white only when both are current
	uint16_t iconColor = pairOnline ? TFT_WHITE : TFT_RED;
	batteryTemp.updateText(cTof(displayData.batteryTemperature), iconColor);
	batteryAmps.updateText(displayData.batteryAmpValue, iconColor);
	// BT2 values - color based on device status
	uint16_t bt2Color = getStatusColor(displayData.bt2Status);
	chargerTemp.updateText(cTof(displayData.chargerTemperature), bt2Color);
	solarAmps.updateText(displayData.solarAmpValue, bt2Color);
	alternaterAmps.updateText(displayData.alternaterAmpValue, bt2Color);

	//Sparklines
	int slLen=70; int slHeight=20;
	int slX=moonConfig.x+35-(slLen/2)+(moonConfig.width/2);
	int slY=moonConfig.y-30;
	lcd.fillRect(slX, slY, slLen+2, slHeight,TFT_BLACK);
    nightSparkAh.draw(slX, slY, slLen, slHeight);
	nightAh.updateText((int)(nightSparkAh.findAvg()*(double)(nightSparkAh.getElements()/(3600.0/NIGHT_AH_INT))));  

	slX=calendarConfig.x-(slLen/2)+(calendarConfig.width/2);
	slY=calendarConfig.y-30;
	lcd.fillRect(slX, slY, slLen+2, slHeight,TFT_BLACK);
    daySparkAh.draw(slX, slY, slLen, slHeight);

	dayAh.updateText((int)(daySparkAh.findAvg()*(double)(daySparkAh.getElements()/(3600.0/DAY_AH_INT))));  

	//Battery heater
	if(displayData.heater)  { lcd.drawBitmap(heaterConfig.x,heaterConfig.y,heaterConfig.bmArray,heaterConfig.width,heaterConfig.height,heaterConfig.color);}
	else		{ lcd.drawBitmap(heaterConfig.x,heaterConfig.y,heaterConfig.bmArray,heaterConfig.width,heaterConfig.height,TFT_BLACK);}

	//Update C and D MOS: green = both batteries, orange = only one, grey = neither
	cmosIndicator.updateCircle(mosCountColor(displayData.cmosCount));
	dmosIndicator.updateCircle(mosCountColor(displayData.dmosCount));
}

// Time as the screen shows it: days from 48 h up ("9.7d", "12d"), else hours ("2.5h", "14h")
static void formatDuration(char* buf, size_t len, float hours)
{
	if(hours >= 240) snprintf(buf, len, "%.0fd", hours / 24);
	else if(hours >= 48) snprintf(buf, len, "%.1fd", hours / 24);
	else if(hours >= 10) snprintf(buf, len, "%.0fh", hours);
	else snprintf(buf, len, "%.1fh", hours);
}

/*
 * updatePairView() - The one number under the bar (owner, 2027-01-01)
 * - Discharging or resting: time left at the 24 h average load, "left" below
 * - Charging (pair amps above PAIR_CHARGING_AMPS): time to full = Ah missing / charge amps, "to full" below
 * - "est" is added while the numbers are the gauge's estimate, not the shunt's
 * Grey = last known value, red = low. Volts, Ah and the rest are on the battery screen (press).
 */
void Layout::updatePairView(bool pairOnline)
{
	// Not current (e.g. shunt not heard): red like the other devices, the bar goes grey (updateBitmaps)
	uint16_t pairColor = !pairOnline ? TFT_RED : (displayData.pairLowVoltage ? TFT_RED : TFT_WHITE);
	int pairX = battery1Config.x + 31;
	int y = battery1Config.y + battery1Config.height + 8;

	// 0 is drawn as "--", which should only mean unknown
	float percent = displayData.pairKnown ? max(0.1f, displayData.pairPercent) : 0;
	// "81% est" while the values are the gauge's estimate (shunt not heard)
	pairPercentText.drawCenterText(pairX, battery1Config.y - 15, percent, 0, displayData.pairEstimated ? "% est" : "%", 1, pairColor);

	char value[12];
	const char* label;
	float missingAh = PAIR_CAPACITY_AH - displayData.pairAhLeft;
	if(!displayData.pairKnown)
	{
		strcpy(value, "--");
		label = "left";
	}
	else if(displayData.netAmps > PAIR_CHARGING_AMPS)
	{
		if(missingAh < 1) strcpy(value, "full");
		else formatDuration(value, sizeof(value), missingAh / displayData.netAmps);
		label = "to full";
	}
	else
	{
		if(displayData.pairHoursLeft < 0.05f) strcpy(value, "--");
		else formatDuration(value, sizeof(value), displayData.pairHoursLeft);
		label = "left";
	}
	// Discharging: the 24 h average and the current draw side by side, in font 2 to fit
	// the ~95 px column ("12d | 3.4d", "avg | now"). Charging: time to full at the
	// current rate only (there is no average charge rate), in font 4.
	char sub[24];
	if(displayData.pairKnown && strcmp(label, "left") == 0)
	{
		char now[12];
		if(displayData.netAmps < -0.05f) formatDuration(now, sizeof(now), displayData.pairAhLeft / -displayData.netAmps);
		else strcpy(now, "--");
		char both[28];
		snprintf(both, sizeof(both), "%s | %s", value, now);
		pairHoursLeft.drawCenterString(pairX, y + 4, both, 2, pairColor);
		strcpy(sub, "avg | now");
	}
	else
	{
		pairHoursLeft.drawCenterString(pairX, y, value, 4, pairColor);
		strcpy(sub, label);
	}
	pairEst.drawCenterString(pairX, y + 28, sub, 1, TFT_LIGHTGREY);
}
float Layout::cTof(float c)
{
	return (c * 9.0 / 5.0) + 32.0;
}

uint16_t Layout::getStatusColor(DeviceStatus status)
{
    switch(status) {
        case DEVICE_OFFLINE:
        case DEVICE_STALE:
            return TFT_RED;  // Red text for both stale and offline
        case DEVICE_ONLINE:
        default:
            return TFT_WHITE;
    }
}

/*
 * showBT2Detail() - Display Renogy BT2 charger detail screen
 * 
 * Shows comprehensive data from the BT2 charge controller.
 * Triggered by touching the van/solar icon region on main screen.
 * Touch anywhere to return to main screen.
 * 
 * TWO-COLUMN LAYOUT:
 * 
 * LEFT COLUMN - Solar & Alternator:
 * - Solar: Voltage, Current, Power
 * - Alternator: Voltage, Current, Power
 * - Today's totals: Amp Hours, Watt Hours, Peak Current, Peak Power
 * 
 * RIGHT COLUMN - Battery & Limits:
 * - Battery: SOC%, Voltage, Max Charge Current, Controller Temp, Capacity
 * - Limits: Low Voltage cutoff, High Voltage cutoff
 * 
 * If BT2 is not connected, shows "Not Connected" message in red.
 * 
 * Register data is read directly from BT2Reader via getRegister()->value.
 * Temperature is converted from Celsius to Fahrenheit for display.
 */
void Layout::showBT2Detail(BT2Reader* bt2Reader)
{
	// Clear the screen
	lcd.fillScreen(TFT_BLACK);
	
	// Title
	lcd.setTextColor(TFT_YELLOW);
	lcd.setTextSize(2);
	lcd.setCursor(10, 5);
	lcd.print("BT2 Charge Controller");
	
	if(!bt2Reader || !bt2Reader->isConnected()) {
		lcd.setTextColor(TFT_RED);
		lcd.setTextSize(3);
		lcd.setCursor(lcd.width()/2 - 80, lcd.height()/2 - 20);
		lcd.print("Not Connected");
		
		lcd.setTextColor(TFT_DARKGREY);
		lcd.setTextSize(2);
		lcd.setCursor(lcd.width()/2 - 80, lcd.height() - 30);
		lcd.print("Touch to return");
		return;
	}
	
	// Two-column layout: Left column for Solar/Alt, Right column for Battery/Stats
	// Screen is 480x320
	int leftCol = 10;
	int rightCol = 250;
	int lineHeight = 18;
	int y = 30;
	
	lcd.setTextSize(1);  // Smaller text for data density
	
	// === LEFT COLUMN: Solar & Alternator ===
	lcd.setTextColor(BATTERY_FILL);
	lcd.setCursor(leftCol, y);
	lcd.print("-- SOLAR --");
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Voltage:  %.1fV", bt2Reader->getRegisterValue(RENOGY_SOLAR_VOLTAGE) / 10.0);
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Current:  %.2fA", bt2Reader->getRegisterValue(RENOGY_SOLAR_CURRENT) / 100.0);
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Power:    %dW", bt2Reader->getRegisterValue(RENOGY_SOLAR_POWER));
	y += lineHeight + 5;
	
	lcd.setTextColor(TFT_LIGHTGREY);
	lcd.setCursor(leftCol, y);
	lcd.print("-- ALTERNATOR --");
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Voltage:  %.1fV", bt2Reader->getRegisterValue(RENOGY_ALTERNATOR_VOLTAGE) / 10.0);
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Current:  %.2fA", bt2Reader->getRegisterValue(RENOGY_ALTERNATOR_CURRENT) / 100.0);
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Power:    %dW", bt2Reader->getRegisterValue(RENOGY_ALTERNATOR_POWER));
	y += lineHeight + 5;
	
	lcd.setTextColor(TFT_WHITE);
	lcd.setCursor(leftCol, y);
	lcd.print("-- TODAY --");
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Amp Hours:   %d Ah", bt2Reader->getRegisterValue(RENOGY_TODAY_AMP_HOURS));
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Watt Hours:  %d Wh", bt2Reader->getRegisterValue(RENOGY_TODAY_POWER));
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Peak Curr:   %.2fA", bt2Reader->getRegisterValue(RENOGY_TODAY_HIGHEST_CURRENT) / 100.0);
	y += lineHeight;
	
	lcd.setCursor(leftCol, y);
	lcd.printf("Peak Power:  %dW", bt2Reader->getRegisterValue(RENOGY_TODAY_HIGHEST_POWER));
	
	// === RIGHT COLUMN: Battery ===
	y = 30;
	lcd.setTextColor(TFT_CYAN);
	lcd.setCursor(rightCol, y);
	lcd.print("-- BATTERY --");
	y += lineHeight;
	
	lcd.setCursor(rightCol, y);
	lcd.printf("SOC:      %d%%", bt2Reader->getRegisterValue(RENOGY_AUX_BATT_SOC));
	y += lineHeight;
	
	lcd.setCursor(rightCol, y);
	lcd.printf("Voltage:  %.1fV", bt2Reader->getRegisterValue(RENOGY_AUX_BATT_VOLTAGE) / 10.0);
	y += lineHeight;
	
	lcd.setCursor(rightCol, y);
	lcd.printf("Max Chrg: %.2fA", bt2Reader->getRegisterValue(RENOGY_MAX_CHARGE_CURRENT) / 100.0);
	y += lineHeight;
	
	lcd.setCursor(rightCol, y);
	lcd.printf("Ctrl Tmp: %.0fF", cTof(bt2Reader->getTemperature()));
	y += lineHeight;
	
	lcd.setCursor(rightCol, y);
	lcd.printf("Capacity: %d Ah", bt2Reader->getRegisterValue(RENOGY_AUX_BATT_CAPACITY));
	y += lineHeight + 5;
	
	lcd.setTextColor(TFT_ORANGE);
	lcd.setCursor(rightCol, y);
	lcd.print("-- LIMITS --");
	y += lineHeight;
	
	lcd.setCursor(rightCol, y);
	lcd.printf("Low V:    %.1fV", bt2Reader->getRegisterValue(RENOGY_AUX_BATT_LOW_VOLTAGE) / 10.0);
	y += lineHeight;
	
	lcd.setCursor(rightCol, y);
	lcd.printf("High V:   %.1fV", bt2Reader->getRegisterValue(RENOGY_AUX_BATT_HIGH_VOLTAGE) / 10.0);
	
	// Touch prompt at bottom
	lcd.setTextColor(TFT_DARKGREY);
	lcd.setCursor(lcd.width()/2 - 50, lcd.height() - 15);
	lcd.print("Touch to return");
}

SparkLine<float> *Layout::getDaySparkPtr()
{
	return &daySparkAh;
}

SparkLine<float> *Layout::getNightSparkPtr()
{
	return &nightSparkAh;
}


/*
 * showBatteryDetail() / updateBatteryDetail() - The battery screen (owner, 2027-01-01)
 *
 * Opened by a short touch on the battery area or icon; a touch anywhere returns.
 * Top line: the pair (shunt when heard, else the gauge estimate, marked "est").
 * Two columns, one per SOK BMS: charge, the gauge's corrected percent ("Est"), volts, amps, temperature, cycles,
 * capacity, charge/discharge switches, heating, protection, last heard, and the
 * four cell voltages (0xF4 packet, "--" until one has arrived).
 * White = current, red = stale or offline (last values).
 * showBatteryDetail() draws what doesn't change; updateBatteryDetail() redraws
 * only the values, padded over a black background, so nothing flickers.
 */
#define BD_LINE_H   20
#define BD_TOP      74
#define BD_VALUE_DX 108

static const char* bdLabels[] = {"Charge", "Est", "Volts", "Amps", "Temp", "Cycles", "Capacity", "Chg/Dis", "Heat", "Protect", "Heard"};
static const int bdLines = sizeof(bdLabels) / sizeof(bdLabels[0]);

void Layout::showBatteryDetail()
{
	lcd.fillScreen(TFT_BLACK);
	lcd.setTextFont(1);
	lcd.setTextSize(2);
	lcd.setTextColor(TFT_YELLOW, TFT_BLACK);
	lcd.setCursor(10, 5);
	lcd.print("Batteries");

	int cols[2] = {10, 250};
	const char* names[2] = {"Bat1 BMS", "Bat2 BMS"};
	for(int b = 0; b < 2; b++)
	{
		lcd.setTextColor(TFT_CYAN, TFT_BLACK);
		lcd.setCursor(cols[b], BD_TOP - 22);
		lcd.print(names[b]);
		lcd.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
		for(int i = 0; i < bdLines; i++)
		{
			lcd.setCursor(cols[b], BD_TOP + i * BD_LINE_H);
			lcd.print(bdLabels[i]);
		}
	}
	lcd.setTextSize(1);
	lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
	lcd.setCursor(lcd.width() - 100, lcd.height() - 10);
	lcd.print("Touch to return");
}

static void bdValue(int x, int y, uint16_t color, const char* text)
{
	char buf[16];
	snprintf(buf, sizeof(buf), "%-10s", text);  // Pad: overwrites a longer old value
	lcd.setTextColor(color, TFT_BLACK);
	lcd.setCursor(x, y);
	lcd.print(buf);
}

void Layout::updateBatteryDetail(SOKReader* sok1, SOKReader* sok2, float est1, float est2)
{
	lcd.setTextFont(1);
	lcd.setTextSize(2);

	// The pair
	char line[48];
	uint16_t pairColor = displayData.pairStatus == DEVICE_ONLINE ? TFT_WHITE : TFT_RED;
	snprintf(line, sizeof(line), "Pair %.2fV %+.1fA %.0fAh%s", displayData.pairVolts, displayData.netAmps,
		displayData.pairAhLeft, displayData.pairEstimated ? " est" : "");
	char padded[48];
	snprintf(padded, sizeof(padded), "%-38s", line);
	lcd.setTextColor(pairColor, TFT_BLACK);
	lcd.setCursor(10, 28);
	lcd.print(padded);

	// The worst fault, next to the title ("" = all green); font 2 so it ends before the "!!"
	lcd.fillRect(130, 2, lcd.width() - CHECK_MARK_X - 132, 22, TFT_BLACK);
	lcd.setTextFont(2);
	lcd.setTextSize(1);
	lcd.setTextColor(displayData.checkLevel == 2 ? TFT_RED : TFT_YELLOW, TFT_BLACK);
	lcd.setCursor(130, 6);
	lcd.print(displayData.checkText);
	drawCheckMark();
	lcd.setTextFont(1);
	lcd.setTextSize(2);

	SOKReader* soks[2] = {sok1, sok2};
	DeviceStatus status[2] = {displayData.sok1Status, displayData.sok2Status};
	int cols[2] = {10, 250};
	char v[24];
	for(int b = 0; b < 2; b++)
	{
		SOKReader* s = soks[b];
		if(!s) continue;
		int x = cols[b] + BD_VALUE_DX;
		uint16_t c = status[b] == DEVICE_ONLINE ? TFT_WHITE : TFT_RED;
		int i = 0;
		snprintf(v, sizeof(v), "%d%%", s->getSoc());                     bdValue(x, BD_TOP + BD_LINE_H * i++, c, v);
		float est = b == 0 ? est1 : est2;                                // Gauge: BMS percent minus hidden Ah
		if(est < 0) strcpy(v, "--"); else snprintf(v, sizeof(v), "%.0f%%", est);
		bdValue(x, BD_TOP + BD_LINE_H * i++, TFT_LIGHTGREY, v);
		snprintf(v, sizeof(v), "%.3fV", s->getVolts());                  bdValue(x, BD_TOP + BD_LINE_H * i++, c, v);
		snprintf(v, sizeof(v), "%+.2fA", s->getAmps());                  bdValue(x, BD_TOP + BD_LINE_H * i++, c, v);
		snprintf(v, sizeof(v), "%.0fF", cTof(s->getTemperature()));      bdValue(x, BD_TOP + BD_LINE_H * i++, c, v);
		snprintf(v, sizeof(v), "%d", s->getCycles());                    bdValue(x, BD_TOP + BD_LINE_H * i++, c, v);
		snprintf(v, sizeof(v), "%.1fAh", s->getCapacity());              bdValue(x, BD_TOP + BD_LINE_H * i++, c, v);
		if(s->isCMOSKnown())
			snprintf(v, sizeof(v), "%s/%s", s->isCMOS() ? "on" : "OFF", s->isDMOS() ? "on" : "OFF");
		else
			strcpy(v, "--");
		bdValue(x, BD_TOP + BD_LINE_H * i++, (s->isCMOSKnown() && (!s->isCMOS() || !s->isDMOS())) ? TFT_ORANGE : c, v);
		bdValue(x, BD_TOP + BD_LINE_H * i++, s->isHeating() ? TFT_ORANGE : c, s->isHeating() ? "on" : "off");
		bdValue(x, BD_TOP + BD_LINE_H * i++, s->isProtected() ? TFT_RED : c, s->isProtected() ? "TRIPPED" : "ok");
		uint32_t age = s->getLastHeardMs() / 1000;
		if(age < 120) snprintf(v, sizeof(v), "%lus ago", (unsigned long)age);
		else snprintf(v, sizeof(v), "%lum ago", (unsigned long)(age / 60));
		bdValue(x, BD_TOP + BD_LINE_H * i++, c, v);

		// Cells, small
		char cells[40];
		if(s->hasCells())
			snprintf(cells, sizeof(cells), "Cells %.3f %.3f %.3f %.3f V", s->getCellMv(0) / 1000.0, s->getCellMv(1) / 1000.0,
				s->getCellMv(2) / 1000.0, s->getCellMv(3) / 1000.0);
		else
			strcpy(cells, "Cells --");
		char cellsPadded[44];
		snprintf(cellsPadded, sizeof(cellsPadded), "%-38s", cells);
		lcd.setTextSize(1);
		lcd.setTextColor(c, TFT_BLACK);
		lcd.setCursor(cols[b], BD_TOP + BD_LINE_H * bdLines + 4);
		lcd.print(cellsPadded);
		lcd.setTextSize(2);
	}
}