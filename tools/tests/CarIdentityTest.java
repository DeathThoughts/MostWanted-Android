package com.racas.mostwanted;
import java.util.HashMap;
import java.util.Map;
import java.nio.charset.StandardCharsets;
public final class CarIdentityTest {
    private static void expect(String path,String metadata,String data,String id) throws Exception {
        Map<String,byte[]> mod=new HashMap<>();
        mod.put(metadata,data.getBytes(StandardCharsets.US_ASCII));
        String resolved=CarConverter.resolveCarName(mod,path);
        if(!id.equals(resolved)) throw new AssertionError(path+": "+resolved);
    }
    public static void main(String[] args) throws Exception {
        expect("ADDONS/CARS_REPLACE/GEOMETRY.BIN","ADDONS/CARS_REPLACE/CAR.INI","[car]\r\ninternal=copsport\r\n","COPSPORT");
        expect("BMW M3/GEOMETRY.BIN","BMW M3/CAR.INI","[car]\r\ninternal=bmwm3gtr\r\n","BMWM3GTR");
        expect("Chair/Binary/scripts/Car/GEOMETRY.BIN","Chair/Binary/scripts/install.end","move_file override relative absolute Car\\GEOMETRY.BIN CARS\\VCHAIR\\GEOMETRY.BIN\r\n","VCHAIR");
        expect("Skyline/data/GEOMETRY.BIN","Skyline/data/Binary/installend.end","add_string LANGUAGES\\ENGLISH.BIN STRBlocks GLOBAL AUTO CARNAME_NISSAN_SKYLINEU \"Nissan Skyline\"\r\n","SKYLINEU");
        expect("BMW/_setup/car/GEOMETRY.BIN","BMW/_setup/scripts/install.end","move_file override relative absolute car\\GEOMETRY.BIN CARS\\BMWM3\\GEOMETRY.BIN\r\n","BMWM3");
        System.out.println("Car identity regression tests passed");
    }
}
