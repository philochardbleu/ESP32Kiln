// PID AutoTune, included in the sketch so that no library has to be installed.
// Taken from https://github.com/tom131313/Arduino-PID-AutoTune-Library (PID_AutoTune_v0).
// Changes: file, class and include guard renamed, so that another PID_AutoTune_v0
// in the Arduino libraries folder is never used; DIRECT and REVERSE come from PID_v1.h.
//
// Original notice:

/**********************************************************************************************
 * Arduino PID AutoTune Library - Version 0.0.1
 * by Brett Beauregard <br3ttb@gmail.com> brettbeauregard.com
 *
 * This Library is ported from the AutotunerPID Toolkit by William Spinelli
 * (http://www.mathworks.com/matlabcentral/fileexchange/4652) 
 * Copyright (c) 2004
 *
 * This Library is licensed under the BSD License:
 * Redistribution and use in source and binary forms, with or without 
 * modification, are permitted provided that the following conditions are 
 * met:
 * 
 *     * Redistributions of source code must retain the above copyright 
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright 
 *       notice, this list of conditions and the following disclaimer in 
 *       the documentation and/or other materials provided with the distribution
 *       
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" 
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE 
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE 
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE 
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR 
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF 
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS 
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN 
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) 
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE 
 * POSSIBILITY OF SUCH DAMAGE.
 **********************************************************************************************/

#ifndef ESP32KILN_AUTOTUNE_H
#define ESP32KILN_AUTOTUNE_H

#include <PID_v1.h>  // DIRECT, REVERSE

// control types:
#define PI_CONTROL 0
#define PID_CONTROL 1

class KilnATune
{
  public:
  //commonly used functions **************************************************************************
	KilnATune(double* Input, double* Output, double* Setpoint, unsigned long* Millis, int ControllerDirection);
												// * Constructor

    int Runtime();						   		// * Similar to the PID Compute function, returns:
    											// 0 a time step toward tuning has been completed okay
    											// 1 tuning completed for better or for worse; no longer running tuning
    											// 2 called too quickly; time step has not elapsed; no action taken
    											// 3 a peak was found and tuning parameters are available; additional tuning attempts will be made

    void Cancel();								// * Stops the AutoTune
	
	void SetOutputStep(double);					// * how far above and below the starting value will the output step?
	double GetOutputStep();						//
	
	void SetControlType(int); 					// * Determines if the tuning parameters returned will be PI (D=0)
	int GetControlType();						//   or PID.  (0=PI, 1=PID)
	
	void SetLookbackTime(int);					// * how far back are we looking to identify peaks
	int GetLookbackTime();						//
	
	void SetSampleTime(int);					// * millisec

	void SetNoiseBand(double);					// * the autotune will ignore signal chatter smaller than this value
	double GetNoiseBand();						//   this should be accurately set
	
	double GetKp();								// * once autotune is complete (Runtime returns 1 or 3),
	double GetKi();								//   these functions contain the computed tuning parameters.
	double GetKd();								//
	double GetKu();								//
	double GetPu();								//
	double GetPeak_1();							// * time last maximum found
	double GetPeak_2();							// * time 2nd to the last maximum found
	void SetControllerDirection(int);	 		// * Sets the Direction, or "Action" of the controller. DIRECT
										  	  	//   means the output will increase when error is positive. REVERSE
										  	  	//   means the opposite.  it's very unlikely that this will be needed
										  	  	//   once it is set in the constructor.
  private:
    void FinishUp();
    void SetKuPu();
	bool isMax, isMin;
	double *input, *output, *setpoint;
	unsigned long *millis; // System time in milliseconds
	double noiseBand;
	int controlType;
	bool running;
	unsigned long peak1, peak2, lastTime;
	unsigned long sampleTime;
	int nLookBack;
	int controllerDirection;
	int peakType;
	double lastInputs[101];
	int inputCount;
    double peaks[10];
	int peakCount;
	bool justchanged;
	bool justevaled;
	double absMax, absMin;
	double oStep;
	double outputStart;
	double Ku, Pu;
};
#endif
